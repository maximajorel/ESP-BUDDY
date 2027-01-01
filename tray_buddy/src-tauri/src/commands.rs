//! Los comandos que el popover llama con `invoke`.
//!
//! Regla de la casa: ninguna función de acá toca HTTP antes de soltar el lock
//! del store. Un `MutexGuard` a través de un `await` no compila (`AppState` no es
//! `Sync` con el guard vivo), y aunque compilara sería un deadlock esperando el
//! turno.

use crate::api::{Api, ApiError, CalendarEventInput, CalendarEvents, CalendarMonth, Status};
use crate::hermes::{self, Chat, ChatError, Kind, Target, UiEvent};
use crate::store::{self, Connection, Store};
use serde::Serialize;
use serde_json::Value;
use std::path::PathBuf;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Mutex;
use std::time::{SystemTime, UNIX_EPOCH};
use tauri::{
    AppHandle, Emitter, LogicalSize, Manager, PhysicalPosition, State, WebviewWindow,
};

/// Evento que la ventana del chat escucha para dibujar el turno. Es uno solo para
/// todos los tipos de evento: el `kind` viaja adentro del payload, así el
/// frontend no tiene que saber cuántos nombres existen.
pub const CHAT_EVENT: &str = "buddy://chat";

/// Tamaños lógicos del popover: el de `tauri.conf.json` y el de la agenda
/// desplegada (S5). La ventana mide 8px más de ancho que la losa porque la losa
/// negra se dibuja desplazada 7px dentro del rectángulo transparente.
pub const POPOVER_COMPACT: (f64, f64) = (388.0, 660.0);
pub const POPOVER_EXPANDED: (f64, f64) = (520.0, 820.0);

fn popover_logical_size(expanded: bool) -> LogicalSize<f64> {
    let (width, height) = if expanded {
        POPOVER_EXPANDED
    } else {
        POPOVER_COMPACT
    };
    LogicalSize::new(width, height)
}

/// Deja la ventana en el tamaño que pide la preferencia guardada. No la mueve:
/// el popover se ancla y se muestra en `main.rs`, y ahí el pico se recoloca con
/// el tamaño real recién leído.
pub fn apply_popover_size(window: &WebviewWindow, expanded: bool) {
    let _ = window.set_size(popover_logical_size(expanded));
}

/// Lo que devuelve `popover_expand`: el tamaño lógico aplicado.
#[derive(Debug, Clone, Copy, Serialize)]
pub struct PopoverSize {
    pub width: f64,
    pub height: f64,
    pub expanded: bool,
    /// Si está fijado (no se esconde al hacer clic afuera).
    pub pinned: bool,
}

impl PopoverSize {
    fn of(expanded: bool, pinned: bool) -> Self {
        let (width, height) = if expanded {
            POPOVER_EXPANDED
        } else {
            POPOVER_COMPACT
        };
        Self {
            width,
            height,
            expanded,
            pinned,
        }
    }
}

pub struct AppState {
    dir: PathBuf,
    store: Mutex<Store>,
    /// El turno en curso, si hay alguno. Vive en su propio candado y no dentro
    /// del store: el store es lo que se guarda en disco y esto es lo que dura un
    /// turno.
    chat: Mutex<ChatRuntime>,
}

/// El turno en curso y quién tiene derecho a contarlo.
#[derive(Default)]
struct ChatRuntime {
    /// `run_id` que el servidor devolvió al arrancar.
    run: Option<String>,
    /// Contador que cambia en cada envío. Un pump viejo ve una generación
    /// distinta de la suya y se va solo: es la única forma de que un turno
    /// nuevo reemplace al anterior sin matar tareas a mano.
    generation: u64,
    /// Hay un `approval.request` esperando una decisión del dueño.
    pending_approval: bool,
}

impl AppState {
    pub fn new(dir: PathBuf) -> Self {
        let store = store::load(&dir);
        Self {
            dir,
            store: Mutex::new(store),
            chat: Mutex::new(ChatRuntime::default()),
        }
    }

    /// Si el dueño dejó el popover grande (S5). `main.rs` lo consulta al abrir.
    pub fn expanded(&self) -> bool {
        self.lock().expanded
    }

    /// Si el popover está fijado. `main.rs` lo consulta cuando la ventana pierde
    /// el foco: fijado no se esconde, sin fijar sí.
    pub fn pinned(&self) -> bool {
        self.lock().pinned
    }

    /// Si el chat está fijado. Misma pregunta, otra preferencia: son dos
    /// ventanas con dos comportamientos.
    pub fn chat_pinned(&self) -> bool {
        self.lock().chat_pinned
    }

    /// Si hay una aprobación esperando. `main.rs` lo consulta antes de esconder
    /// el chat al perder el foco: una pregunta que pide permiso no se puede
    /// volver invisible.
    pub fn chat_pending(&self) -> bool {
        self.chat().pending_approval
    }

    /// Generación del turno vigente. La consulta el `cancel` del pump desde otra
    /// tarea, así que tiene que ser barata y no bloquear nada.
    pub fn chat_generation(&self) -> u64 {
        self.chat().generation
    }

    fn chat(&self) -> std::sync::MutexGuard<'_, ChatRuntime> {
        self.chat.lock().unwrap_or_else(|poison| poison.into_inner())
    }

    /// `run_id` del turno en curso, si hay uno **de verdad**. Durante la reserva
    /// el `run_id` todavía está vacío: parar o aprobar un run sin id sería
    /// mandar un pedido a `/v1/runs//stop`.
    fn chat_run(&self) -> Option<String> {
        let run = self.chat().run.clone()?;
        if run.is_empty() {
            None
        } else {
            Some(run)
        }
    }

    /// ¿Hay un turno ocupando el lugar? La reserva cuenta: es lo que impide que
    /// dos envíos arranquen dos agentes en el homelab.
    fn chat_running(&self) -> bool {
        self.chat().run.is_some()
    }

    fn set_pending_approval(&self, pending: bool) {
        self.chat().pending_approval = pending;
    }

    /// Suelta el turno, pero sólo si la generación sigue siendo la de este pump:
    /// un turno viejo que termina no puede borrar el `run_id` del nuevo.
    fn finish_run(&self, generation: u64) {
        let mut runtime = self.chat();
        if runtime.generation == generation {
            runtime.run = None;
            runtime.pending_approval = false;
        }
    }

    /// Copia de la conexión de Hermes. Es una copia y no el guard a propósito:
    /// el guard no puede cruzar un `await`.
    fn hermes_target(&self) -> Option<Target> {
        self.lock().hermes.clone()
    }

    fn lock(&self) -> std::sync::MutexGuard<'_, Store> {
        // Un poison no puede perder la conexión del dueño: se toma el valor y
        // sigue. Lo peor que queda es un store a medio escribir en memoria, y
        // eso lo reemplaza el próximo `connection_save`.
        self.store.lock().unwrap_or_else(|poison| poison.into_inner())
    }

    fn snapshot(&self) -> Result<(Connection, Option<String>), ApiError> {
        let store = self.lock();
        match &store.connection {
            Some(connection) => Ok((connection.clone(), store.session.clone())),
            None => Err(ApiError {
                code: 0,
                message: "Todavía no configuraste el equipo".to_string(),
            }),
        }
    }

    fn api(&self) -> Result<Api, ApiError> {
        let (connection, session) = self.snapshot()?;
        Api::new(&connection, session)
    }

    fn persist(&self, store: &Store) -> Result<(), ApiError> {
        store::save(&self.dir, store).map_err(ApiError::transport)
    }
}

#[tauri::command]
pub async fn connection_load(state: State<'_, AppState>) -> Result<Option<Connection>, ApiError> {
    Ok(state.lock().connection.clone())
}

/// Valida contra el equipo antes de guardar (S3): una IPv4 que no responde no se
/// escribe en disco, así el popover no arranca apuntando a la nada.
#[tauri::command]
pub async fn connection_save(
    state: State<'_, AppState>,
    address: String,
) -> Result<Connection, ApiError> {
    let connection = store::parse_connection(&address).map_err(ApiError::transport)?;
    let probe = Api::new(&connection, None)?;
    // Si el equipo no contesta, esto corta acá y el disco no se toca.
    probe.status().await?;

    {
        let mut store = state.lock();
        adopt_connection(&mut store, connection.clone());
        state.persist(&store)?;
    }
    Ok(connection)
}

/// Adoptar un equipo nuevo invalida la sesión: el `sid` pertenece al equipo que
/// la abrió, y mandárselo a otro sólo puede terminar en un 401 confuso.
fn adopt_connection(store: &mut Store, connection: Connection) {
    let same_device = store.connection.as_ref() == Some(&connection);
    if !same_device {
        store.session = None;
    }
    store.connection = Some(connection);
}

/// Busca equipos Buddy alcanzables por IPv4 (S6): mDNS en cada interfaz local,
/// sondeo unicast de las subredes privadas de la tabla de rutas y, primero, el
/// último equipo guardado con su puerto. Corre en un hilo de bloqueo hasta
/// agotar `timeout_ms`: la UI muestra la tarjeta de "Buscando en tu red"
/// mientras tanto y descarta la respuesta si el dueño cancela la búsqueda.
#[tauri::command]
pub async fn discover_buddies(
    state: State<'_, AppState>,
    timeout_ms: Option<u64>,
) -> Result<Vec<crate::discovery::DiscoveredBuddy>, ApiError> {
    let ms = timeout_ms
        .unwrap_or(crate::discovery::DEFAULT_TIMEOUT_MS)
        .clamp(400, 6000);
    let saved = state
        .lock()
        .connection
        .as_ref()
        .map(|connection| (connection.host.clone(), connection.port));
    tauri::async_runtime::spawn_blocking(move || {
        crate::discovery::discover_with_saved(std::time::Duration::from_millis(ms), saved)
    })
    .await
    .map_err(|e| ApiError::transport(format!("La búsqueda no terminó: {e}")))
}

#[tauri::command]
pub async fn connection_forget(state: State<'_, AppState>) -> Result<(), ApiError> {
    let mut store = state.lock();
    store.connection = None;
    store.session = None;
    state.persist(&store)
}

#[tauri::command]
pub async fn device_status(state: State<'_, AppState>) -> Result<Status, ApiError> {
    state.api()?.status().await
}

#[tauri::command]
pub async fn device_screen(state: State<'_, AppState>, index: u8) -> Result<(), ApiError> {
    state.api()?.set_screen(index).await
}

#[tauri::command]
pub async fn device_focus(state: State<'_, AppState>, seconds: u32) -> Result<(), ApiError> {
    state.api()?.set_focus(seconds).await
}

/// Brillo del LCD sin sesión del panel (S3). El firmware lo trata como escritura
/// pública y angosta: no hay nada que loguear ni credencial que guardar.
#[tauri::command]
pub async fn device_lcd(state: State<'_, AppState>, brightness: u8) -> Result<(), ApiError> {
    state.api()?.set_lcd(brightness).await
}

/// Color, nivel y efecto de la tira RGB, también sin sesión (S3).
#[tauri::command]
pub async fn device_led(
    state: State<'_, AppState>,
    red: u8,
    green: u8,
    blue: u8,
    level: u8,
    effect: u8,
) -> Result<(), ApiError> {
    state.api()?.set_led(red, green, blue, level, effect).await
}

/// Abre la sesión del panel una vez y guarda sólo el token (S8). La contraseña
/// se manda y se olvida: no toca el disco ni el log.
#[tauri::command]
pub async fn panel_login(
    state: State<'_, AppState>,
    user: String,
    pass: String,
) -> Result<bool, ApiError> {
    let api = state.api()?;
    let token = api.login(&user, &pass).await?;
    match token {
        Some(token) => {
            let mut store = state.lock();
            store.session = Some(token);
            state.persist(&store)?;
            Ok(true)
        }
        // El equipo contestó 200 sin cookie: no hay sesión que guardar.
        None => Ok(false),
    }
}

#[tauri::command]
pub async fn panel_logout(state: State<'_, AppState>) -> Result<(), ApiError> {
    let mut store = state.lock();
    store.session = None;
    state.persist(&store)
}

/// `/api/calendar*` es privado incluso para leer (los títulos de los eventos no
/// son para cualquiera en el AP), así que esto puede volver 401 y el popover
/// pide la sesión del panel en vez de inventar datos.
#[tauri::command]
pub async fn panel_calendar(state: State<'_, AppState>) -> Result<Value, ApiError> {
    state.api()?.calendar().await
}

/// La agenda del día (S4) sale del mismo prefijo privado, así que un 401 también
/// llega con `code: 401` y el popover pide la sesión en vez de inventar filas.
#[tauri::command]
pub async fn panel_calendar_events(
    state: State<'_, AppState>,
) -> Result<CalendarEvents, ApiError> {
    state.api()?.events().await
}

/// Alta de un evento desde el tray (S2b). El equipo es el que tiene el permiso de
/// Google; la app sólo manda el evento y muestra la frase que vuelve cuando algo
/// sale mal ("Ese evento cambió en otro lado", "El permiso es de sólo lectura").
#[tauri::command]
pub async fn panel_event_create(
    state: State<'_, AppState>,
    event: CalendarEventInput,
) -> Result<(), ApiError> {
    state.api()?.create_event(&event).await
}

#[tauri::command]
pub async fn panel_event_update(
    state: State<'_, AppState>,
    event: CalendarEventInput,
) -> Result<(), ApiError> {
    state.api()?.update_event(&event).await
}

#[tauri::command]
pub async fn panel_event_delete(
    state: State<'_, AppState>,
    id: String,
    etag: String,
) -> Result<(), ApiError> {
    state.api()?.delete_event(&id, &etag).await
}

/// El mes de la grilla (S2): el equipo lo pide a Google en ese momento, así que
/// puede tardar segundos. La navegación manda el año y el mes que el dueño
/// eligió; nada se calcula acá.
#[tauri::command]
pub async fn panel_calendar_month(
    state: State<'_, AppState>,
    year: i32,
    month: i32,
) -> Result<CalendarMonth, ApiError> {
    state.api()?.month(year, month).await
}

/// Preferencia guardada, sin tocar la ventana: el popover la lee al arrancar para
/// pintar el botón correcto antes de que el dueño lo toque.
#[tauri::command]
pub async fn popover_state(state: State<'_, AppState>) -> Result<PopoverSize, ApiError> {
    let store = state.lock();
    Ok(PopoverSize::of(store.expanded, store.pinned))
}

/// Fija o suelta el popover. Fijado no se esconde al hacer clic afuera y queda
/// arriba; suelto se comporta como cualquier popover.
///
/// Se guarda antes de tocar la ventana: si el guardado falla, el botón no miente
/// —el error vuelve al popover y el tilde no cambia—.
#[tauri::command]
pub async fn popover_pin(
    state: State<'_, AppState>,
    window: WebviewWindow,
    pinned: bool,
) -> Result<bool, ApiError> {
    let store = {
        let mut store = state.lock();
        store.pinned = pinned;
        store.clone()
    };
    state.persist(&store)?;
    // Fijado también significa arriba: si no, el pin no se ve como "lo quiero a
    // mano" y la ventana se va detrás de la siguiente.
    let _ = window.set_always_on_top(pinned);
    Ok(pinned)
}

/// Agranda o achica el popover (S5) y recuerda la elección.
///
/// La esquina inferior derecha no se mueve, porque es donde vive el pico que
/// apunta al icono de la bandeja: la ventana crece hacia arriba y hacia la
/// izquierda. El delta se mide en píxeles físicos porque `outer_position` viene
/// en físicos; mezclar unidades corre el pico varios píxeles con escalado 125%.
#[tauri::command]
pub async fn popover_expand(
    state: State<'_, AppState>,
    window: WebviewWindow,
    expanded: bool,
) -> Result<PopoverSize, ApiError> {
    let pinned = state.lock().pinned;
    let target = popover_logical_size(expanded);
    let scale = window.scale_factor().unwrap_or(1.0);
    let target_px = target.to_physical::<u32>(scale);
    let current_px = window.outer_size().map_err(resize_failed)?;
    let origin = window.outer_position().map_err(resize_failed)?;

    window.set_size(target).map_err(resize_failed)?;

    let dx = target_px.width as i32 - current_px.width as i32;
    let dy = target_px.height as i32 - current_px.height as i32;
    let corner = PhysicalPosition::new(origin.x - dx, origin.y - dy);
    window.set_position(corner).map_err(resize_failed)?;

    {
        let mut store = state.lock();
        if store.expanded != expanded {
            store.expanded = expanded;
            state.persist(&store)?;
        }
    }
    Ok(PopoverSize::of(expanded, pinned))
}

fn resize_failed(err: impl std::fmt::Display) -> ApiError {
    ApiError::transport(format!("No pude cambiar el tamaño del popover: {err}"))
}

/// Abre `http://<ip>/admin` en el navegador del sistema (S7). Sin shell: el
/// `rundll32` de Windows recibe la URL como argumento, no como línea de comando
/// interpretada, así que un host raro no puede convertirse en ejecución.
#[tauri::command]
pub async fn open_panel(state: State<'_, AppState>) -> Result<(), ApiError> {
    let url = format!("{}/admin", state.api()?.base_url());
    open_url(&url).map_err(ApiError::transport)
}

fn open_url(url: &str) -> Result<(), String> {
    #[cfg(target_os = "windows")]
    let result = std::process::Command::new("rundll32")
        .arg("url.dll,FileProtocolHandler")
        .arg(url)
        .spawn();
    #[cfg(target_os = "macos")]
    let result = std::process::Command::new("open").arg(url).spawn();
    #[cfg(all(unix, not(target_os = "macos")))]
    let result = std::process::Command::new("xdg-open").arg(url).spawn();

    result
        .map(|_| ())
        .map_err(|err| format!("No pude abrir el panel en el navegador: {err}"))
}

// ── Chat de Sofía (Hermes) ───────────────────────────────────────────────────

/// Lo que la ventana del chat pinta al abrirse. `profiles` es la lista de
/// perfiles que se pueden elegir: ningún endpoint del contrato publicado lista
/// los perfiles, así que se compone con el perfil configurado (S3). Con uno solo
/// la ventana lo dibuja como etiqueta, no como un desplegable de una opción.
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ChatState {
    pub configured: bool,
    pub base_url: String,
    pub profile: String,
    pub profiles: Vec<String>,
    pub pinned: bool,
    pub pending_approval: bool,
}

impl ChatState {
    fn of(state: &AppState) -> Self {
        let (target, pinned) = {
            let store = state.lock();
            (store.hermes.clone(), store.chat_pinned)
        };
        let pending_approval = state.chat_pending();
        match target {
            Some(target) => Self {
                configured: true,
                profiles: vec![target.profile.clone()],
                base_url: target.base_url,
                profile: target.profile,
                pinned,
                pending_approval,
            },
            None => Self {
                configured: false,
                base_url: String::new(),
                profile: String::new(),
                profiles: Vec::new(),
                pinned,
                pending_approval,
            },
        }
    }
}

/// El resultado del diagnóstico de S7: cada pregunta con su respuesta, y el
/// error con nombre propio para que la ventana diga qué arreglar.
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Probe {
    pub health: bool,
    pub key: bool,
    pub error: Option<ChatError>,
}

impl Probe {
    fn failed(error: ChatError) -> Self {
        Self {
            health: false,
            key: false,
            error: Some(error),
        }
    }
}

/// Lo que devuelve `chat_send`: el turno que acaba de arrancar.
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct StartedRun {
    pub run_id: String,
}

/// Lo que devuelve `chat_pin`.
#[derive(Debug, Clone, Copy, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ChatPinned {
    pub pinned: bool,
}

/// Un error del chat con la misma forma que los demás: código y mensaje.
fn chat_error(kind: Kind, code: u16, message: impl Into<String>) -> ChatError {
    ChatError {
        kind,
        code,
        message: message.into(),
    }
}

fn chat_persist_error(err: ApiError) -> ChatError {
    chat_error(Kind::Http, err.code, err.message)
}

fn now_nanos() -> u128 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|elapsed| elapsed.as_nanos())
        .unwrap_or(0)
}

/// Clave de idempotencia por envío: el reloj más un contador, porque dos envíos
/// en el mismo nanosegundo existen y tienen que ser turnos distintos.
static SENDS: AtomicU64 = AtomicU64::new(0);

fn idempotency_key() -> String {
    format!(
        "tray-{}-{}",
        now_nanos(),
        SENDS.fetch_add(1, Ordering::Relaxed)
    )
}

/// Cliente listo para hablar, con la sesión que corresponde a este turno. La
/// key sale del entorno y nunca de acá: si falta, el error lo dice sin valor.
/// Cliente listo para hablar, con la sesión y el perfil que corresponden a este
/// turno. La key sale del entorno y nunca de acá: si falta, el error lo dice sin
/// valor. Sin perfil explícito manda el configurado.
fn chat_for(target: &Target, session: &str, profile: Option<&str>) -> Result<Chat, ChatError> {
    let key = hermes::key_from_env()?;
    let profile = profile.unwrap_or(&target.profile);
    let target = Target::new(&target.base_url, profile, session);
    Chat::new(&target, &key)
}

/// Estado guardado del chat, sin tocar la red ni esperar nada: por eso es
/// sincrónico y no puede fallar.
#[tauri::command]
pub fn chat_state(state: State<'_, AppState>) -> ChatState {
    ChatState::of(&state)
}

/// Conecta con el backend de Sofía y lo guarda.
///
/// El health va primero porque es lo barato y lo que distingue "la dirección no
/// existe" de "la key está mal" (S7). Si no contesta, el disco no se toca. Sin
/// `HERMES_API_KEY` igual se guarda la dirección: la ventana muestra el estado
/// `no_key` y el dueño arregla el entorno sin volver a escribir la URL.
///
/// La sesión se conserva si el backend es el mismo: reconectar no puede borrar
/// la conversación que ya está en curso (S9).
#[tauri::command]
pub async fn chat_connect(
    state: State<'_, AppState>,
    address: String,
) -> Result<ChatState, ChatError> {
    let base_url = hermes::parse_base_url(&address)
        .map_err(|message| chat_error(Kind::NotConfigured, 0, message))?;

    let previous = state.hermes_target();
    let (profile, session_id) = match &previous {
        Some(target) if target.base_url == base_url => {
            (target.profile.clone(), target.session_id.clone())
        }
        _ => ("default".to_string(), hermes::new_session_id(now_nanos())),
    };
    let target = Target::new(&base_url, &profile, &session_id);

    // El health no lleva auth: el cliente se arma con la key o con nada y el
    // chequeo de red vale igual sin credencial.
    let key = hermes::key_from_env().unwrap_or_default();
    Chat::new(&target, &key)?.health().await?;

    {
        let mut store = state.lock();
        store.hermes = Some(target);
        state.persist(&store).map_err(chat_persist_error)?;
    }
    Ok(ChatState::of(&state))
}

/// El diagnóstico de S7, en el orden que distingue las causas: primero `/health`
/// (¿hay red?), después `/v1/models` (¿la key sirve?). La key no sale de acá ni
/// aparece en el error.
#[tauri::command]
pub async fn chat_probe(state: State<'_, AppState>) -> Result<Probe, ChatError> {
    let Some(target) = state.hermes_target() else {
        return Ok(Probe::failed(ChatError::not_configured()));
    };

    let (chat, key_error) = match hermes::key_from_env() {
        Ok(key) => match Chat::new(&target, &key) {
            Ok(chat) => (chat, None),
            Err(error) => return Ok(Probe::failed(error)),
        },
        Err(error) => match Chat::new(&target, "") {
            Ok(chat) => (chat, Some(error)),
            Err(error) => return Ok(Probe::failed(error)),
        },
    };

    // 200 = la dirección y la red están bien. Si esto falla, el problema es el
    // transporte y no la key.
    if let Err(error) = chat.health().await {
        return Ok(Probe::failed(error));
    }
    // Sin key no hay nada que sondear: el 401 sería la consecuencia, no la causa.
    if let Some(error) = key_error {
        return Ok(Probe {
            health: true,
            key: false,
            error: Some(error),
        });
    }
    // 401 acá con /health en 200 significa inequívocamente que la key está mal.
    match chat.models().await {
        Ok(_) => Ok(Probe {
            health: true,
            key: true,
            error: None,
        }),
        Err(error) => Ok(Probe {
            health: true,
            key: false,
            error: Some(error),
        }),
    }
}

/// Arranca un turno y lo sigue en su propia tarea.
///
/// Un solo turno por conversación: dos streams en el mismo hilo no se pueden
/// ordenar. La generación es lo que permite que un envío nuevo reemplace al
/// viejo sin matar la tarea a mano.
#[tauri::command]
pub async fn chat_send(
    app: AppHandle,
    state: State<'_, AppState>,
    text: String,
    session_id: Option<String>,
    profile: Option<String>,
) -> Result<StartedRun, ChatError> {
    let text = text.trim().to_string();
    if text.is_empty() {
        return Err(ChatError {
            kind: Kind::Http,
            code: 0,
            message: "Escribí algo para mandarle a Sofía".to_string(),
        });
    }
    if state.chat_running() {
        return Err(ChatError {
            kind: Kind::Http,
            code: 0,
            message: "Ya hay un turno corriendo".to_string(),
        });
    }

    let target = state.hermes_target().ok_or_else(ChatError::not_configured)?;
    // La sesión de la ventana manda si es válida; si no, la configurada. Un id
    // con saltos de línea sería una inyección de headers, así que se filtra.
    let session = session_id
        .as_deref()
        .and_then(hermes::sanitize_session)
        .unwrap_or_else(|| target.session_id.clone());
    // El perfil que el dueño eligió en el riel, si lo eligió. Viaja en el cuerpo
    // del run, así que un valor raro se descarta y manda el configurado.
    let profile = profile.as_deref().and_then(hermes::sanitize_profile);
    let chat = chat_for(&target, &session, profile.as_deref())?;

    // El turno se reserva ANTES de la espera de red. Chequear y recién después
    // esperar deja una ventana en la que dos envíos en el mismo tick pasan los
    // dos el chequeo y arrancan dos agentes en el homelab. La reserva es un
    // `run_id` vacío que `chat_running` ve y `chat_run` ignora.
    let generation = {
        let mut runtime = state.chat();
        runtime.generation = runtime.generation.wrapping_add(1);
        runtime.run = Some(String::new());
        runtime.pending_approval = false;
        runtime.generation
    };

    let run_id = match chat.start_run(&text, &idempotency_key()).await {
        Ok(run_id) => run_id,
        Err(error) => {
            // El turno no llegó a existir: se suelta la reserva y el error sigue
            // su camino para que la ventana lo muestre.
            state.finish_run(generation);
            return Err(error);
        }
    };
    {
        let mut runtime = state.chat();
        // Si otro envío ya tomó la posta, este run no es de nadie: se descarta
        // el id y el pump que arranca abajo se va solo en el primer chequeo.
        if runtime.generation == generation {
            runtime.run = Some(run_id.clone());
        }
    }
    spawn_pump(app, chat, run_id.clone(), generation);

    Ok(StartedRun { run_id })
}

/// Sigue el run hasta el final y le manda cada evento a la ventana.
///
/// El sink y el cancel tocan el estado con el `AppHandle` y no con el `State`
/// prestado: la tarea puede vivir más que el comando que la arrancó, y `State`
/// sólo vale mientras dura la invocación.
fn spawn_pump(app: AppHandle, chat: Chat, run_id: String, generation: u64) {
    tauri::async_runtime::spawn(async move {
        let sink_app = app.clone();
        let sink = move |event: UiEvent| {
            if let Some(state) = sink_app.try_state::<AppState>() {
                match &event {
                    // Una aprobación pendiente es lo único que significa "hace
                    // falta un humano" (S5).
                    UiEvent::Approval { .. } => state.set_pending_approval(true),
                    // Sólo tres eventos cierran un turno.
                    UiEvent::Done { .. } | UiEvent::Failed { .. } | UiEvent::Cancelled => {
                        state.set_pending_approval(false)
                    }
                    _ => {}
                }
            }
            let _ = sink_app.emit(CHAT_EVENT, &event);
        };

        let cancel_app = app.clone();
        // Un envío nuevo cambia la generación: este pump ya no cuenta la
        // historia y se va sin emitir nada más.
        let cancel = move || match cancel_app.try_state::<AppState>() {
            Some(state) => state.chat_generation() != generation,
            None => true,
        };

        hermes::pump(&chat, &run_id, sink, cancel).await;

        if let Some(state) = app.try_state::<AppState>() {
            state.finish_run(generation);
        }
    });
}

/// Frena el turno en curso. Sin turno no hay nada que hacer: la ventana puede
/// mandar el pedido igual y no es un error.
#[tauri::command]
pub async fn chat_stop(state: State<'_, AppState>) -> Result<(), ChatError> {
    let (Some(target), Some(run_id)) = (state.hermes_target(), state.chat_run()) else {
        return Ok(());
    };
    let session = target.session_id.clone();
    chat_for(&target, &session, None)?.stop(&run_id).await?;
    // El pump va a recibir `run.cancelled`, pero la pregunta ya no está en
    // pantalla: no puede seguir bloqueando el cierre de la ventana.
    state.set_pending_approval(false);
    Ok(())
}

/// Manda la decisión del dueño sobre una aprobación pendiente. El token tiene
/// que ser uno de los que propuso el evento; un 409 conserva el mensaje del
/// servidor ("ya no está pendiente" no es lo mismo que "no existe").
#[tauri::command]
pub async fn chat_approve(state: State<'_, AppState>, choice: String) -> Result<(), ChatError> {
    if choice.trim().is_empty() {
        return Err(chat_error(
            Kind::Http,
            0,
            "No sé qué aprobación mandar",
        ));
    }
    let target = state.hermes_target().ok_or_else(ChatError::not_configured)?;
    let run_id = state.chat_run().ok_or_else(|| {
        chat_error(
            Kind::Http,
            0,
            "No hay ningún run esperando una respuesta",
        )
    })?;
    let session = target.session_id.clone();
    chat_for(&target, &session, None)?.approve(&run_id, &choice).await?;
    state.set_pending_approval(false);
    Ok(())
}

/// Fija o suelta el chat. Igual que el popover: se guarda antes de tocar la
/// ventana, así un error de disco no deja el botón mintiendo.
#[tauri::command]
pub async fn chat_pin(
    state: State<'_, AppState>,
    window: WebviewWindow,
    pinned: bool,
) -> Result<ChatPinned, ApiError> {
    let store = {
        let mut store = state.lock();
        store.chat_pinned = pinned;
        store.clone()
    };
    state.persist(&store)?;
    let _ = window.set_always_on_top(pinned);
    Ok(ChatPinned { pinned })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn state_with(connection: Option<Connection>) -> AppState {
        let dir = std::env::temp_dir().join(format!(
            "buddy-state-{}-{:?}",
            std::process::id(),
            connection
        ));
        let _ = std::fs::remove_dir_all(&dir);
        let state = AppState::new(dir);
        {
            let mut store = state.lock();
            store.connection = connection;
        }
        state
    }

    #[test]
    fn sin_conexion_los_comandos_explican_que_falta() {
        let state = state_with(None);
        let error = state.api().err().expect("sin conexión");
        assert_eq!(error.code, 0);
        assert!(error.message.contains("Todavía no configuraste"));
    }

    #[test]
    fn con_conexion_el_cliente_arma_la_url_del_equipo() {
        let state = state_with(Some(Connection {
            host: "192.168.4.1".to_string(),
            port: 80,
        }));
        let api = state.api().expect("cliente");
        assert_eq!(api.base_url(), "http://192.168.4.1:80");
    }

    #[test]
    fn cambiar_de_equipo_borra_la_sesion_y_el_mismo_equipo_la_conserva() {
        let uno = Connection {
            host: "192.168.4.1".to_string(),
            port: 80,
        };
        let mut store = Store {
            connection: Some(uno.clone()),
            session: Some("sid-vivo".to_string()),
            expanded: false,
            pinned: false,
            chat_pinned: false,
            hermes: None,
        };

        // Reconectar al mismo equipo no expulsa la sesión.
        adopt_connection(&mut store, uno);
        assert_eq!(store.session.as_deref(), Some("sid-vivo"));

        // Otro equipo sí: el token de uno no sirve en el otro.
        adopt_connection(
            &mut store,
            Connection {
                host: "192.168.4.2".to_string(),
                port: 80,
            },
        );
        assert_eq!(store.session, None);
        assert_eq!(store.connection.unwrap().host, "192.168.4.2");
    }

    // ── Chat: estado y generaciones ─────────────────────────────────────────

    fn chat_state_with(target: Option<Target>) -> ChatState {
        let state = state_with(None);
        {
            let mut store = state.lock();
            store.hermes = target;
        }
        ChatState::of(&state)
    }

    #[test]
    fn sin_backend_el_chat_se_anuncia_sin_configurar() {
        let chat = chat_state_with(None);
        assert!(!chat.configured);
        // Direcciones vacías y sin perfiles: la ventana muestra el asistente de
        // conexión en vez de una etiqueta con nada adentro.
        assert_eq!(chat.base_url, "");
        assert_eq!(chat.profile, "");
        assert!(chat.profiles.is_empty());
        assert!(!chat.pinned);
        assert!(!chat.pending_approval);
    }

    #[test]
    fn con_backend_el_chat_devuelve_un_solo_perfil() {
        // Ningún endpoint publica la lista de perfiles (S3): la lista es la del
        // perfil configurado, y con uno solo la ventana lo dibuja como etiqueta.
        let chat = chat_state_with(Some(Target::new(
            "https://sofi.majorel.ar",
            "default",
            "tray-1",
        )));
        assert!(chat.configured);
        assert_eq!(chat.base_url, "https://sofi.majorel.ar");
        assert_eq!(chat.profile, "default");
        assert_eq!(chat.profiles, vec!["default".to_string()]);
    }

    #[test]
    fn el_estado_del_chat_habla_camel_case() {
        // El contrato con la ventana es `baseUrl` / `pendingApproval`; un
        // snake_case acá deja los campos en `undefined` del otro lado.
        let json = serde_json::to_value(chat_state_with(Some(Target::new(
            "https://sofi.majorel.ar",
            "default",
            "tray-1",
        ))))
        .expect("json");
        assert!(json.get("baseUrl").is_some(), "{json}");
        assert!(json.get("pendingApproval").is_some(), "{json}");
        assert!(json.get("profiles").is_some(), "{json}");
    }

    #[test]
    fn un_turno_viejo_no_borra_el_run_del_nuevo() {
        let state = state_with(None);
        let generation = {
            let mut runtime = state.chat();
            runtime.generation = 2;
            runtime.run = Some("run_nuevo".to_string());
            runtime.pending_approval = true;
            runtime.generation
        };

        // El pump de la generación anterior termina tarde: no puede soltar el
        // turno ni la aprobación del que sí está corriendo.
        state.finish_run(1);
        assert_eq!(state.chat_run().as_deref(), Some("run_nuevo"));
        assert!(state.chat_pending());

        // El dueño de la generación vigente sí limpia todo.
        state.finish_run(generation);
        assert_eq!(state.chat_run(), None);
        assert!(!state.chat_pending());
    }

    #[test]
    fn cada_envio_tiene_su_propia_clave_de_idempotencia() {
        // Dos envíos no pueden compartir clave: el servidor los tomaría como el
        // mismo turno y el segundo no llegaría nunca.
        let uno = idempotency_key();
        let otro = idempotency_key();
        assert_ne!(uno, otro);
        assert!(uno.starts_with("tray-"), "{uno}");
    }

    #[test]
    fn la_reserva_bloquea_un_segundo_envio_pero_no_inventa_un_run() {
        let state = state_with(None);
        {
            let mut runtime = state.chat();
            runtime.generation = 7;
            // La reserva: el lugar está tomado, el run todavía no tiene id.
            runtime.run = Some(String::new());
        }
        // Un segundo envío tiene que rebotar acá, no en el homelab.
        assert!(state.chat_running());
        // Y parar o aprobar no puede mandar un pedido por un run sin id.
        assert_eq!(state.chat_run(), None);
    }
}
