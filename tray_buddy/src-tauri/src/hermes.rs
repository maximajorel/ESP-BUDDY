//! Lo único que habla con el backend de Sofía (Hermes Agent).
//!
//! Es un cliente de chat, no un agente: los tools corren en el homelab, del otro
//! lado del socket. Acá no se ejecuta nada, sólo se pide, se escucha y se traduce
//! el wire format a eventos que la ventana sabe dibujar.
//!
//! La key **no** vive en este repo ni en `config.json`: sale de `HERMES_API_KEY`,
//! el entorno del usuario. En logs y mensajes de error nunca aparece, y por eso
//! ningún tipo de este módulo guarda algo más que su presencia.
//!
//! Tres decisiones que pagan caro si se equivocan (ver `odd/tasks/hermes-chat.md`):
//! el nombre del evento viene **dentro** del JSON, no en una línea `event:`; un
//! turno lo cierra únicamente `run.completed` / `run.failed` / `run.cancelled`; y
//! "está pensando" es `tool.progress` con `tool_name: "_thinking"`.

use serde::{Deserialize, Serialize};
use std::time::{Duration, Instant};

/// Health y el sondeo de la key son baratos y tienen que fallar rápido: un
/// indicador de conexión que tarda treinta segundos no es un indicador.
const HEALTH_TIMEOUT: Duration = Duration::from_secs(5);
/// Arrancar un run crea un `AIAgent` del otro lado.
const RUN_TIMEOUT: Duration = Duration::from_secs(30);
/// Parar y aprobar son órdenes, no trabajo: si tardan, algo está mal.
const QUICK_TIMEOUT: Duration = Duration::from_secs(10);
/// Techo propio del stream: el servidor manda keepalive cada 10 s, así que un
/// socket abierto con el run colgado se corta acá en vez de vivir para siempre.
const RUN_MAX: Duration = Duration::from_secs(15 * 60);
const BACKOFF_START: Duration = Duration::from_secs(1);
const BACKOFF_MAX: Duration = Duration::from_secs(30);
/// Largo máximo de una etiqueta de herramienta (S6).
const TOOL_LABEL_MAX: usize = 40;

/// Un problema del chat, clasificado para que la ventana pueda decir **qué**
/// pasó en vez del genérico "error".
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ChatError {
    pub kind: Kind,
    /// HTTP status, o 0 si ni siquiera hubo respuesta.
    pub code: u16,
    pub message: String,
}

/// Las cuatro cosas distintas que el dueño necesita distinguir (S7).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Kind {
    /// Falta la dirección del backend.
    NotConfigured,
    /// Falta `HERMES_API_KEY` en el entorno.
    NoKey,
    /// No hay con quién hablar: host apagado, DNS, red.
    Offline,
    /// El servidor contestó y rechazó la credencial.
    Key,
    /// El servidor no contestó dentro del plazo.
    Timeout,
    /// Cualquier otra respuesta que no fuera 2xx.
    Http,
}

impl ChatError {
    fn new(kind: Kind, code: u16, message: impl Into<String>) -> Self {
        Self {
            kind,
            code,
            message: message.into(),
        }
    }

    pub fn not_configured() -> Self {
        Self::new(
            Kind::NotConfigured,
            0,
            "Todavía no configuraste el backend de Sofía",
        )
    }

    pub fn no_key() -> Self {
        Self::new(
            Kind::NoKey,
            0,
            "Falta HERMES_API_KEY en el entorno de Windows",
        )
    }
}

/// A dónde le hablamos. Es lo único que se guarda en disco: ni la key ni el
/// historial. `session_id` es propio de esta instalación (S9), para que las
/// pruebas no ensucien la conversación real de la app de escritorio.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Target {
    pub base_url: String,
    pub profile: String,
    pub session_id: String,
}

impl Target {
    pub fn new(base_url: &str, profile: &str, session_id: &str) -> Self {
        let profile = profile.trim();
        Self {
            base_url: parse_base_url(base_url).unwrap_or_default(),
            profile: if profile.is_empty() {
                "default".to_string()
            } else {
                profile.to_string()
            },
            session_id: session_id.to_string(),
        }
    }
}

/// La dirección del backend, normalizada.
///
/// A diferencia de la IPv4 del equipo (`store::parse_connection`, que la rechaza
/// a propósito porque el equipo imprime su IP), Sofía vive detrás de un proxy con
/// dominio. El esquema es obligatorio: adivinarlo es cómo un `http` silencioso
/// termina mandando la key en texto plano por la red.
pub fn parse_base_url(raw: &str) -> Result<String, String> {
    let text = raw.trim().trim_end_matches('/');
    if text.is_empty() {
        return Err("Falta la dirección del backend de Sofía".to_string());
    }
    let lower = text.to_ascii_lowercase();
    if !lower.starts_with("http://") && !lower.starts_with("https://") {
        return Err("La dirección tiene que empezar con https:// o http://".to_string());
    }
    let rest = text.split_once("://").map(|(_, rest)| rest).unwrap_or("");
    if rest.is_empty() || rest.chars().any(char::is_whitespace) {
        return Err("Esa dirección no parece válida".to_string());
    }
    Ok(text.to_string())
}

/// `tray-<8 hex>`: un prefijo por instalación, estable entre arranques (S9).
pub fn new_session_id(seed: u128) -> String {
    format!("tray-{:08x}", (seed & 0xffff_ffff) as u32)
}

/// Deja un id de sesión que se pueda mandar en un header HTTP.
///
/// El id viaja en `X-Hermes-Session-Id`, así que un valor con saltos de línea
/// sería una inyección de headers: se acepta sólo `[A-Za-z0-9-]`, hasta 64
/// caracteres. Un valor que no sirve se descarta y el que decide es el store.
pub fn sanitize_session(raw: &str) -> Option<String> {
    sanitize_token(raw, 64, |c| c.is_ascii_alphanumeric() || c == '-')
}

/// Deja un nombre de perfil que se pueda mandar en el cuerpo del run. Va en
/// JSON, así que no puede inyectar headers, pero un valor de 10 KB o con
/// espacios es un error de la UI y no un perfil.
pub fn sanitize_profile(raw: &str) -> Option<String> {
    sanitize_token(raw, 64, |c| {
        c.is_ascii_alphanumeric() || c == '-' || c == '_' || c == '.'
    })
}

fn sanitize_token(raw: &str, max: usize, allowed: fn(char) -> bool) -> Option<String> {
    let value = raw.trim();
    if value.is_empty() || value.len() > max {
        return None;
    }
    if !value.chars().all(allowed) {
        return None;
    }
    Some(value.to_string())
}

/// La key sale del entorno del usuario y de ningún otro lado (S8).
pub fn key_from_env() -> Result<String, ChatError> {
    match std::env::var("HERMES_API_KEY") {
        Ok(key) if !key.trim().is_empty() => Ok(key.trim().to_string()),
        _ => Err(ChatError::no_key()),
    }
}

/// Estado de un run, tal como lo publica `GET /v1/runs/{id}`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Status {
    Queued,
    Running,
    WaitingForApproval,
    Completed,
    Failed,
    Cancelled,
    /// Un estado que este cliente no conoce. No se adivina: se informa.
    Unknown,
}

impl Status {
    pub fn parse(raw: &str) -> Self {
        match raw.trim() {
            "queued" => Self::Queued,
            "running" => Self::Running,
            "waiting_for_approval" => Self::WaitingForApproval,
            "completed" => Self::Completed,
            "failed" => Self::Failed,
            "cancelled" => Self::Cancelled,
            _ => Self::Unknown,
        }
    }

    /// ¿Ya no va a cambiar nada?
    pub fn is_terminal(self) -> bool {
        matches!(self, Self::Completed | Self::Failed | Self::Cancelled)
    }
}

/// Una opción de aprobación, tal como la manda el servidor en `choices[]`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Choice {
    /// El token que se manda de vuelta a `/approval`.
    pub token: String,
    /// Lo que dice el botón.
    pub label: String,
}

impl Choice {
    fn of(token: &str) -> Self {
        let label = match token {
            "once" => "Una vez",
            "session" => "Esta sesión",
            "always" => "Siempre",
            "deny" => "Negar",
            // Un token nuevo no se traduce ni se esconde: se muestra crudo, así
            // el botón existe y el dueño ve qué le están pidiendo.
            other => other,
        };
        Self {
            token: token.to_string(),
            label: label.to_string(),
        }
    }
}

/// Los botones de la burbuja de aprobación salen del evento, nunca de una lista
/// fija (S6). Los tokens repetidos se colapsan: dos botones iguales son un botón
/// que miente.
pub fn choices(raw: &[String]) -> Vec<Choice> {
    let mut seen: Vec<&str> = Vec::new();
    let mut out = Vec::new();
    for token in raw {
        let token = token.trim();
        if token.is_empty() || seen.contains(&token) {
            continue;
        }
        seen.push(token);
        out.push(Choice::of(token));
    }
    out
}

/// Etiqueta de una herramienta: el nombre, nada más (S6). Los argumentos pueden
/// traer rutas, comandos y contenido de archivos, y no viajan a la UI.
pub fn tool_label(name: &str) -> String {
    let name = name.trim();
    if name.is_empty() {
        return "herramienta".to_string();
    }
    if name.chars().count() <= TOOL_LABEL_MAX {
        return name.to_string();
    }
    // Cortar por caracteres, no por bytes: un nombre con acentos no puede
    // quedar partido en dos.
    let mut out: String = name.chars().take(TOOL_LABEL_MAX - 1).collect();
    out.push('…');
    out
}

/// Lo que la ventana del chat dibuja. Cada variante es una decisión visual
/// distinta, y `null` no es una de ellas: un evento desconocido no se dibuja.
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum UiEvent {
    /// `tool.progress` con `_thinking`.
    Thinking,
    /// Una herramienta empezó. Sólo el nombre.
    Tool { label: String },
    /// Una herramienta terminó (o falló).
    ToolDone { label: String },
    /// Un pedazo de la respuesta.
    Delta { text: String },
    /// El texto completo de la respuesta, de una: cierra cualquier delta.
    Text { text: String },
    /// El run está frenado esperando una decisión humana.
    Approval { command: String, choices: Vec<Choice> },
    /// El turno cerró bien. `partial` e `interrupted` no son un detalle: un run
    /// "completed" puede haber sido cortado a la mitad.
    Done {
        text: String,
        partial: bool,
        interrupted: bool,
    },
    Failed { message: String },
    Cancelled,
    /// Llegó `replay.truncated`: se perdió parte de la respuesta y hay que
    /// decirlo en vez de dejar un hueco silencioso.
    Truncated,
    /// Se cortó el stream y se está reintentando.
    Disconnected { message: String },
}

/// El wire format de un evento de Hermes, ya como struct.
#[derive(Debug, Default, Deserialize)]
struct Wire {
    #[serde(default)]
    event: String,
    #[serde(default)]
    tool_name: String,
    #[serde(default)]
    delta: String,
    #[serde(default)]
    output: String,
    #[serde(default)]
    text: String,
    #[serde(default)]
    command: String,
    #[serde(default)]
    message: String,
    #[serde(default)]
    error: String,
    #[serde(default)]
    choices: Vec<String>,
    #[serde(default)]
    partial: bool,
    #[serde(default)]
    interrupted: bool,
}

impl Wire {
    /// El nombre del tool puede venir como `tool` en vez de `tool_name`; el
    /// documento fija `tool_name` y el catálogo menciona `tool.progress` para
    /// `_thinking`. Se acepta el campo vacío sin romper.
    fn terminal(&self) -> bool {
        matches!(
            self.event.as_str(),
            "run.completed" | "run.failed" | "run.cancelled"
        )
    }
}

/// Traduce un evento del wire a una decisión de dibujo. `None` es "esto no se
/// dibuja", no "esto falló".
fn ui_event(wire: &Wire) -> Option<UiEvent> {
    match wire.event.as_str() {
        "tool.progress" if wire.tool_name == "_thinking" => Some(UiEvent::Thinking),
        // Cualquier otro `tool.progress` es progreso de una herramienta que ya
        // se anunció al empezar: repetirlo llenaría el hilo de ruido.
        "tool.progress" => None,
        "tool.started" => Some(UiEvent::Tool {
            label: tool_label(&wire.tool_name),
        }),
        "tool.completed" | "tool.failed" => Some(UiEvent::ToolDone {
            label: tool_label(&wire.tool_name),
        }),
        "assistant.delta" | "message.delta" => Some(UiEvent::Delta {
            text: wire.delta.clone(),
        }),
        "assistant.completed" => {
            let text = if wire.output.is_empty() {
                wire.text.clone()
            } else {
                wire.output.clone()
            };
            Some(UiEvent::Text { text })
        }
        "approval.request" => Some(UiEvent::Approval {
            command: wire.command.clone(),
            choices: choices(&wire.choices),
        }),
        "run.completed" => Some(UiEvent::Done {
            text: if wire.output.is_empty() {
                wire.text.clone()
            } else {
                wire.output.clone()
            },
            partial: wire.partial,
            interrupted: wire.interrupted,
        }),
        "run.failed" => Some(UiEvent::Failed {
            message: if wire.error.is_empty() {
                if wire.message.is_empty() {
                    "El run falló".to_string()
                } else {
                    wire.message.clone()
                }
            } else {
                wire.error.clone()
            },
        }),
        "run.cancelled" => Some(UiEvent::Cancelled),
        "replay.truncated" => Some(UiEvent::Truncated),
        _ => None,
    }
}

/// Un frame SSE ya separado de sus líneas.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Frame {
    pub id: Option<i64>,
    pub data: String,
}

/// Decodificador de SSE por líneas.
///
/// El servidor manda el nombre del evento **dentro** del JSON, así que acá no se
/// mira `event:`; sí se miran `id:` (para reanudar) y los `:` de keepalive, que
/// se descartan sin cortar el frame.
#[derive(Debug, Default)]
pub struct Decoder {
    buf: String,
    id: Option<i64>,
    data: Vec<String>,
}

impl Decoder {
    /// Alimenta un chunk —que puede cortar un frame al medio— y devuelve los
    /// frames que quedaron completos.
    pub fn push(&mut self, chunk: &str) -> Vec<Frame> {
        self.buf.push_str(chunk);
        let mut out = Vec::new();
        // Los saltos pueden venir `\r\n`; se normaliza en la lectura de línea.
        while let Some(cut) = self.buf.find('\n') {
            let line: String = self.buf.drain(..=cut).collect();
            let line = line.trim_end_matches(['\n', '\r']);
            if let Some(frame) = self.line(line) {
                out.push(frame);
            }
        }
        out
    }

    /// Cierra el frame que quedó sin su línea en blanco final, si tiene datos.
    /// Un stream que se corta con el último `data:` adentro no pierde el evento.
    pub fn flush(&mut self) -> Option<Frame> {
        if !self.buf.is_empty() {
            let rest = std::mem::take(&mut self.buf);
            let rest = rest.trim_end_matches(['\n', '\r']);
            if let Some(frame) = self.line(rest) {
                return Some(frame);
            }
        }
        self.take()
    }

    fn line(&mut self, line: &str) -> Option<Frame> {
        if line.is_empty() {
            return self.take();
        }
        if line.starts_with(':') {
            // `: open`, `: keepalive`. El socket sigue vivo: no es un frame.
            return None;
        }
        let (field, value) = match line.split_once(':') {
            Some((field, value)) => (field, value.strip_prefix(' ').unwrap_or(value)),
            None => (line, ""),
        };
        match field {
            "data" => self.data.push(value.to_string()),
            "id" => self.id = value.trim().parse().ok(),
            // `event:` y `retry:` no se usan: el nombre vive en el JSON y el
            // backoff lo decide este cliente (el servidor no manda `retry:`).
            _ => {}
        }
        None
    }

    fn take(&mut self) -> Option<Frame> {
        if self.data.is_empty() {
            self.id = None;
            return None;
        }
        let data = self.data.join("\n");
        self.data.clear();
        let id = self.id.take();
        Some(Frame { id, data })
    }
}

/// El cliente. `reqwest::Client` es un `Arc` por dentro: clonarlo es barato y es
/// lo que permite que el pump del stream viva en su propia tarea.
#[derive(Clone)]
pub struct Chat {
    base: String,
    key: String,
    session: String,
    /// El perfil con el que corren los runs de este cliente. Sale del `Target`,
    /// que ya lo normaliza: un perfil vacío es `default`.
    profile: String,
    http: reqwest::Client,
}

impl Chat {
    pub fn new(target: &Target, key: &str) -> Result<Self, ChatError> {
        let http = reqwest::Client::builder()
            // Sólo el connect tiene tope: el stream de eventos es largo por
            // diseño, y un timeout total lo cortaría en el medio de un run.
            .connect_timeout(HEALTH_TIMEOUT)
            .build()
            .map_err(|err| ChatError::new(Kind::Http, 0, format!("No pude preparar el cliente HTTP: {err}")))?;
        Ok(Self {
            base: target.base_url.clone(),
            key: key.to_string(),
            session: target.session_id.clone(),
            profile: target.profile.clone(),
            http,
        })
    }

    pub fn base_url(&self) -> &str {
        &self.base
    }

    fn url(&self, path: &str) -> String {
        format!("{}{}", self.base, path)
    }

    fn request(&self, method: reqwest::Method, path: &str) -> reqwest::RequestBuilder {
        self.http
            .request(method, self.url(path))
            .header(reqwest::header::AUTHORIZATION, format!("Bearer {}", self.key))
            .header("X-Hermes-Session-Id", &self.session)
    }

    async fn send(&self, request: reqwest::RequestBuilder, timeout: Duration) -> Result<reqwest::Response, ChatError> {
        let response = request
            .timeout(timeout)
            .send()
            .await
            .map_err(|err| describe(&err, &self.base))?;
        let code = response.status().as_u16();
        if !(200..300).contains(&code) {
            let body = response.text().await.unwrap_or_default();
            return Err(status_error(code, &body));
        }
        Ok(response)
    }

    /// `GET /health`, sin auth. Primera parada del diagnóstico: si esto falla, el
    /// problema es la red y no la key (S7).
    pub async fn health(&self) -> Result<(), ChatError> {
        let response = self
            .http
            .get(self.url("/health"))
            .timeout(HEALTH_TIMEOUT)
            .send()
            .await
            .map_err(|err| describe(&err, &self.base))?;
        let code = response.status().as_u16();
        if !(200..300).contains(&code) {
            return Err(status_error(code, ""));
        }
        Ok(())
    }

    /// `GET /v1/models`. Con auth: un 401 acá y un 200 en `/health` significan
    /// inequívocamente "la key está mal".
    pub async fn models(&self) -> Result<Vec<String>, ChatError> {
        let response = self
            .send(self.request(reqwest::Method::GET, "/v1/models"), HEALTH_TIMEOUT)
            .await?;
        let body: serde_json::Value = response.json().await.unwrap_or(serde_json::Value::Null);
        let ids = body
            .get("data")
            .and_then(|data| data.as_array())
            .map(|items| {
                items
                    .iter()
                    .filter_map(|item| item.get("id").and_then(|id| id.as_str()))
                    .map(str::to_string)
                    .collect()
            })
            .unwrap_or_default();
        Ok(ids)
    }

    /// `POST /v1/runs`. Devuelve el `run_id` que después se sigue por eventos.
    ///
    /// El `Idempotency-Key` evita que un reintento de red duplique el turno; si
    /// el servidor lo rechazara, el error llega tal cual y nadie reintenta a
    /// ciegas.
    pub async fn start_run(&self, input: &str, idempotency: &str) -> Result<String, ChatError> {
        let body = serde_json::json!({ "input": input, "profile": self.profile });
        let request = self
            .request(reqwest::Method::POST, "/v1/runs")
            .header("Idempotency-Key", idempotency)
            .json(&body);
        let response = self.send(request, RUN_TIMEOUT).await?;
        let value: serde_json::Value = response.json().await.unwrap_or(serde_json::Value::Null);
        match value.get("run_id").and_then(|id| id.as_str()) {
            Some(run_id) if !run_id.is_empty() => Ok(run_id.to_string()),
            _ => Err(ChatError::new(
                Kind::Http,
                0,
                "El servidor arrancó el run pero no devolvió su identificador",
            )),
        }
    }

    /// `GET /v1/runs/{id}`. Sirve para saber si un run ya terminó cuando el
    /// stream no se pudo abrir: sin esto, reconectar contra un run muerto es un
    /// bucle.
    pub async fn run_status(&self, run_id: &str) -> Result<Status, ChatError> {
        let response = self
            .send(
                self.request(reqwest::Method::GET, &format!("/v1/runs/{run_id}")),
                QUICK_TIMEOUT,
            )
            .await?;
        let value: serde_json::Value = response.json().await.unwrap_or(serde_json::Value::Null);
        let raw = value
            .get("status")
            .and_then(|status| status.as_str())
            .unwrap_or_default();
        Ok(Status::parse(raw))
    }

    /// `POST /v1/runs/{id}/stop`.
    pub async fn stop(&self, run_id: &str) -> Result<(), ChatError> {
        let request = self.request(
            reqwest::Method::POST,
            &format!("/v1/runs/{run_id}/stop"),
        );
        self.send(request, QUICK_TIMEOUT).await.map(|_| ())
    }

    /// `POST /v1/runs/{id}/approval`. El token tiene que ser uno de los que el
    /// evento propuso: el servidor contesta 400 si no.
    pub async fn approve(&self, run_id: &str, choice: &str) -> Result<(), ChatError> {
        let request = self
            .request(
                reqwest::Method::POST,
                &format!("/v1/runs/{run_id}/approval"),
            )
            .json(&serde_json::json!({ "choice": choice }));
        self.send(request, QUICK_TIMEOUT).await.map(|_| ())
    }

    /// `GET /v1/runs/{id}/events`. Sin timeout total: el stream dura lo que dura
    /// el run, y un tope acá cortaría la respuesta a la mitad.
    pub async fn events(&self, run_id: &str, last_seq: Option<i64>) -> Result<reqwest::Response, ChatError> {
        let path = match last_seq {
            Some(seq) => format!("/v1/runs/{run_id}/events?last_seq={seq}"),
            None => format!("/v1/runs/{run_id}/events"),
        };
        let response = self
            .request(reqwest::Method::GET, &path)
            .send()
            .await
            .map_err(|err| describe(&err, &self.base))?;
        let code = response.status().as_u16();
        if !(200..300).contains(&code) {
            let body = response.text().await.unwrap_or_default();
            return Err(status_error(code, &body));
        }
        Ok(response)
    }
}

/// Sigue un run hasta su final, traduciendo cada frame a un `UiEvent`.
///
/// Es genérico sobre el sumidero y la cancelación a propósito: así el mismo
/// camino que corre en la app se puede probar contra un servidor SSE de mentira,
/// sin ventana y sin Tauri.
pub async fn pump<F, C>(chat: &Chat, run_id: &str, mut sink: F, mut cancel: C)
where
    F: FnMut(UiEvent),
    C: FnMut() -> bool,
{
    let started = Instant::now();
    let mut backoff = BACKOFF_START;
    let mut last_seq: Option<i64> = None;

    loop {
        if cancel() || started.elapsed() > RUN_MAX {
            return;
        }
        let mut response = match chat.events(run_id, last_seq).await {
            Ok(response) => {
                backoff = BACKOFF_START;
                response
            }
            Err(error) => {
                // Antes de reintentar: puede que el run ya haya terminado y el
                // stream nunca vaya a abrirse. Preguntarlo evita el bucle.
                if let Ok(status) = chat.run_status(run_id).await {
                    if status.is_terminal() {
                        sink(match status {
                            Status::Completed => UiEvent::Done {
                                text: String::new(),
                                partial: false,
                                interrupted: true,
                            },
                            Status::Cancelled => UiEvent::Cancelled,
                            _ => UiEvent::Failed {
                                message: "El run terminó antes de que se abriera el stream"
                                    .to_string(),
                            },
                        });
                        return;
                    }
                }
                sink(UiEvent::Disconnected {
                    message: error.message,
                });
                tokio::time::sleep(backoff).await;
                backoff = (backoff * 2).min(BACKOFF_MAX);
                continue;
            }
        };

        let mut decoder = Decoder::default();
        loop {
            if cancel() || started.elapsed() > RUN_MAX {
                return;
            }
            let chunk = match response.chunk().await {
                Ok(Some(bytes)) => bytes,
                // El servidor cerró el stream.
                Ok(None) => break,
                Err(error) => {
                    sink(UiEvent::Disconnected {
                        message: describe(&error, chat.base_url()).message,
                    });
                    break;
                }
            };
            let text = String::from_utf8_lossy(&chunk);
            for frame in decoder.push(&text) {
                if let Some(seq) = frame.id {
                    last_seq = Some(seq);
                }
                let wire: Wire = match serde_json::from_str(&frame.data) {
                    Ok(wire) => wire,
                    // Un `data:` que no es JSON no se inventa: se saltea.
                    Err(_) => continue,
                };
                if wire.terminal() {
                    if let Some(event) = ui_event(&wire) {
                        sink(event);
                    }
                    return;
                }
                if let Some(event) = ui_event(&wire) {
                    sink(event);
                }
            }
        }

        // El stream se cerró sin evento terminal: se reintenta desde el último
        // `seq` que vimos, con el backoff propio (el servidor no manda `retry:`).
        sink(UiEvent::Disconnected {
            message: "Se cortó la conexión con Sofía".to_string(),
        });
        tokio::time::sleep(backoff).await;
        backoff = (backoff * 2).min(BACKOFF_MAX);
    }
}

/// Clasifica un fallo de transporte. Nunca imprime la key: sólo la dirección.
fn describe(err: &reqwest::Error, base: &str) -> ChatError {
    if err.is_timeout() {
        ChatError::new(Kind::Timeout, 0, format!("Sofía no contestó a tiempo en {base}"))
    } else if err.is_connect() {
        ChatError::new(Kind::Offline, 0, format!("No pude conectar con Sofía en {base}"))
    } else if err.is_decode() {
        ChatError::new(Kind::Http, 0, "Sofía contestó algo que no entiendo")
    } else {
        ChatError::new(Kind::Offline, 0, format!("No pude hablar con Sofía en {base}"))
    }
}

/// Traduce el status HTTP a un problema con nombre propio. El 401 es el caso que
/// el diagnóstico distingue de la red, y el cuerpo del error del servidor se
/// prefiere cuando lo hay.
fn status_error(code: u16, body: &str) -> ChatError {
    let detail = serde_json::from_str::<serde_json::Value>(body)
        .ok()
        .and_then(|value| {
            value
                .get("error")
                .or_else(|| value.get("message"))
                .and_then(|message| message.as_str())
                .map(str::to_string)
        })
        .unwrap_or_default();
    match code {
        401 | 403 => ChatError::new(
            Kind::Key,
            code,
            "La key de Hermes fue rechazada: revisá HERMES_API_KEY",
        ),
        409 => ChatError::new(
            Kind::Http,
            code,
            if detail.is_empty() {
                "Esa aprobación ya no está pendiente".to_string()
            } else {
                detail
            },
        ),
        400 => ChatError::new(
            Kind::Http,
            code,
            if detail.is_empty() {
                "El servidor rechazó el pedido".to_string()
            } else {
                detail
            },
        ),
        _ => ChatError::new(
            Kind::Http,
            code,
            if detail.is_empty() {
                format!("Sofía contestó {code}")
            } else {
                detail
            },
        ),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Read, Write};
    use std::net::TcpListener;

    // ── Dirección y key ──────────────────────────────────────────────────────

    #[test]
    fn la_direccion_exige_esquema_y_pierde_la_barra_final() {
        assert_eq!(
            parse_base_url("https://sofi.majorel.ar/").unwrap(),
            "https://sofi.majorel.ar"
        );
        assert_eq!(
            parse_base_url("  http://192.168.100.61:8642  ").unwrap(),
            "http://192.168.100.61:8642"
        );
        // Sin esquema no se adivina: un http silencioso manda la key en claro.
        assert!(parse_base_url("sofi.majorel.ar").is_err());
        assert!(parse_base_url("").is_err());
        assert!(parse_base_url("https://").is_err());
    }

    #[test]
    fn la_sesion_del_panel_lleva_su_prefijo() {
        let id = new_session_id(0xdead_beef_1234);
        // Los 32 bits bajos, en hex: el prefijo es del panel, el resto es azar.
        assert_eq!(id, "tray-beef1234");
        assert!(id.starts_with("tray-"));
        // Estable: la misma semilla da el mismo id, así no se pierde la
        // continuidad entre arranques.
        assert_eq!(id, new_session_id(0xdead_beef_1234));
    }

    #[test]
    fn un_perfil_vacio_cae_en_default() {
        let target = Target::new("https://sofi.majorel.ar", "  ", "tray-1");
        assert_eq!(target.profile, "default");
    }

    #[test]
    fn el_id_de_sesion_no_puede_inyectar_headers() {
        assert_eq!(
            sanitize_session("tray-4c1e"),
            Some("tray-4c1e".to_string())
        );
        // Un salto de línea en el valor sería un header nuevo.
        assert_eq!(sanitize_session("tray-1\r\nX-Otra: si"), None);
        assert_eq!(sanitize_session("tray 1"), None);
        assert_eq!(sanitize_session(""), None);
        assert_eq!(sanitize_session(&"a".repeat(65)), None);
    }

    #[test]
    fn el_perfil_se_filtra_antes_de_mandarlo() {
        assert_eq!(sanitize_profile("sofi"), Some("sofi".to_string()));
        assert_eq!(sanitize_profile("homelab-2"), Some("homelab-2".to_string()));
        assert_eq!(sanitize_profile(" redaccion "), Some("redaccion".to_string()));
        assert_eq!(sanitize_profile("dos palabras"), None);
        assert_eq!(sanitize_profile(""), None);
        assert_eq!(sanitize_profile(&"a".repeat(65)), None);
    }

    // ── Estado y aprobaciones ────────────────────────────────────────────────

    #[test]
    fn los_estados_del_run_se_leen_del_contrato() {
        assert_eq!(Status::parse("queued"), Status::Queued);
        assert_eq!(Status::parse("running"), Status::Running);
        assert_eq!(
            Status::parse("waiting_for_approval"),
            Status::WaitingForApproval
        );
        assert_eq!(Status::parse("completed"), Status::Completed);
        assert_eq!(Status::parse("failed"), Status::Failed);
        assert_eq!(Status::parse("cancelled"), Status::Cancelled);
        // Un estado nuevo no se adivina ni se trata como terminal.
        assert_eq!(Status::parse("paused"), Status::Unknown);
        assert!(!Status::Unknown.is_terminal());
        assert!(Status::Completed.is_terminal());
        assert!(!Status::WaitingForApproval.is_terminal());
    }

    #[test]
    fn los_botones_salen_de_los_choices_del_evento() {
        let raw = vec!["once".to_string(), "session".to_string(), "deny".to_string()];
        let out = choices(&raw);
        assert_eq!(
            out.iter().map(|c| c.label.as_str()).collect::<Vec<_>>(),
            vec!["Una vez", "Esta sesión", "Negar"]
        );
        assert_eq!(out[0].token, "once");

        // La variante con `allow_permanent` trae un cuarto botón.
        let con_siempre = choices(&[
            "once".to_string(),
            "session".to_string(),
            "always".to_string(),
            "deny".to_string(),
        ]);
        assert_eq!(con_siempre.len(), 4);
        assert_eq!(con_siempre[2].label, "Siempre");

        // Un token desconocido no se traduce ni se esconde.
        let raro = choices(&["hasta-manana".to_string()]);
        assert_eq!(raro[0].token, "hasta-manana");
        assert_eq!(raro[0].label, "hasta-manana");

        // Ni vacíos ni repetidos: dos botones iguales son un botón que miente.
        let sucio = choices(&["once".to_string(), String::new(), "once".to_string()]);
        assert_eq!(sucio.len(), 1);
    }

    #[test]
    fn la_etiqueta_de_una_herramienta_es_el_nombre_y_nada_mas() {
        assert_eq!(tool_label("poner_brillo"), "poner_brillo");
        assert_eq!(tool_label("  "), "herramienta");
        let largo = "a".repeat(80);
        let label = tool_label(&largo);
        assert_eq!(label.chars().count(), TOOL_LABEL_MAX);
        assert!(label.ends_with('…'));
        // Cortar por caracteres: un nombre con acentos no se parte en dos.
        let acentos = "ñ".repeat(60);
        assert_eq!(tool_label(&acentos).chars().count(), TOOL_LABEL_MAX);
    }

    // ── El decodificador SSE ─────────────────────────────────────────────────

    fn frames(chunks: &[&str]) -> Vec<Frame> {
        let mut decoder = Decoder::default();
        let mut out = Vec::new();
        for chunk in chunks {
            out.extend(decoder.push(chunk));
        }
        out
    }

    #[test]
    fn un_frame_entero_sale_con_su_seq() {
        // El keepalive de apertura se descarta y no se lleva el frame que sigue.
        let out = frames(&[
            ": open\n\nid: 0\ndata: {\"event\":\"message.delta\",\"delta\":\"OK\",\"seq\":0}\n\n",
        ]);
        assert_eq!(out.len(), 1);
        assert_eq!(out[0].id, Some(0));
        // Dos frames seguidos conservan cada uno su `seq`.
        let out = frames(&[
            "id: 0\ndata: {\"event\":\"message.delta\",\"delta\":\"OK\"}\n\nid: 2\ndata: {\"event\":\"run.completed\"}\n\n",
        ]);
        assert_eq!(out.len(), 2);
        assert_eq!(out[0].id, Some(0));
        assert_eq!(out[1].id, Some(2));
    }

    #[test]
    fn un_frame_partido_al_medio_se_arma_igual() {
        let out = frames(&[
            "id: 7\ndata: {\"eve",
            "nt\":\"tool.started\",\"too",
            "l_name\":\"poner_brillo\"}\n",
            "\n",
        ]);
        assert_eq!(out.len(), 1);
        assert_eq!(out[0].id, Some(7));
        assert_eq!(out[0].data, "{\"event\":\"tool.started\",\"tool_name\":\"poner_brillo\"}");
    }

    #[test]
    fn dos_frames_en_un_solo_chunk_no_se_pierde_el_segundo() {
        let out = frames(&[
            "data: {\"event\":\"a\"}\n\ndata: {\"event\":\"b\"}\n\n",
        ]);
        assert_eq!(out.len(), 2);
        assert_eq!(out[0].data, "{\"event\":\"a\"}");
        assert_eq!(out[1].data, "{\"event\":\"b\"}");
    }

    #[test]
    fn el_keepalive_solo_no_es_un_frame() {
        assert!(frames(&[": keepalive\n\n: keepalive\n\n"]).is_empty());
    }

    #[test]
    fn un_stream_que_corta_sin_linea_en_blanco_no_pierde_el_evento() {
        let mut decoder = Decoder::default();
        assert!(decoder.push("id: 9\ndata: {\"event\":\"run.completed\"}").is_empty());
        let last = decoder.flush().expect("el frame pendiente");
        assert_eq!(last.id, Some(9));
        assert!(last.data.contains("run.completed"));
    }

    // ── Wire → UI ────────────────────────────────────────────────────────────

    fn wire(json: &str) -> Wire {
        serde_json::from_str(json).expect("wire")
    }

    #[test]
    fn pensar_es_un_tool_progress_llamado_thinking() {
        let event = wire(r#"{"event":"tool.progress","tool_name":"_thinking","seq":1}"#);
        assert_eq!(ui_event(&event), Some(UiEvent::Thinking));
        // Cualquier otro progreso no llena el hilo.
        let otro = wire(r#"{"event":"tool.progress","tool_name":"terminal"}"#);
        assert_eq!(ui_event(&otro), None);
    }

    #[test]
    fn una_herramienta_se_anuncia_con_su_nombre_y_sin_argumentos() {
        let event = wire(
            r#"{"event":"tool.started","tool_name":"terminal",
                "args":{"command":"ssh homelab 'rm -rf /'"}}"#,
        );
        assert_eq!(
            ui_event(&event),
            Some(UiEvent::Tool {
                label: "terminal".to_string()
            })
        );
        // El payload con el comando no sobrevive al mapeo.
        assert!(!format!("{:?}", ui_event(&event)).contains("rm -rf"));
    }

    #[test]
    fn un_run_completado_cortado_se_informa_como_cortado() {
        let event = wire(
            r#"{"event":"run.completed","output":"OK","partial":true,"interrupted":true}"#,
        );
        assert_eq!(
            ui_event(&event),
            Some(UiEvent::Done {
                text: "OK".to_string(),
                partial: true,
                interrupted: true,
            })
        );
    }

    #[test]
    fn la_aprobacion_llega_con_los_botones_del_servidor() {
        let event = wire(
            r#"{"event":"approval.request","command":"ssh homelab 'gcalcli agenda'",
                "choices":["once","session","always","deny"]}"#,
        );
        match ui_event(&event) {
            Some(UiEvent::Approval { command, choices }) => {
                assert_eq!(command, "ssh homelab 'gcalcli agenda'");
                assert_eq!(choices.len(), 4);
                assert_eq!(choices[2].token, "always");
            }
            other => panic!("esperaba una aprobación, llegó {other:?}"),
        }
    }

    #[test]
    fn solo_tres_eventos_cierran_un_turno() {
        for event in ["run.completed", "run.failed", "run.cancelled"] {
            assert!(
                Wire {
                    event: event.to_string(),
                    ..Default::default()
                }
                .terminal(),
                "{event} tiene que cerrar el turno"
            );
        }
        for event in ["message.delta", "tool.started", "approval.request", "tool.progress"] {
            assert!(
                !Wire {
                    event: event.to_string(),
                    ..Default::default()
                }
                .terminal(),
                "{event} no cierra nada"
            );
        }
    }

    #[test]
    fn un_evento_desconocido_no_se_dibuja() {
        assert_eq!(ui_event(&wire(r#"{"event":"futuro.desconocido"}"#)), None);
    }

    #[test]
    fn un_run_fallido_sin_campos_no_queda_vacio() {
        assert_eq!(
            ui_event(&wire(r#"{"event":"run.failed"}"#)),
            Some(UiEvent::Failed {
                message: "El run falló".to_string()
            })
        );
    }

    // ── Errores ──────────────────────────────────────────────────────────────

    #[test]
    fn un_401_se_informa_como_key_rechazada_y_no_como_red() {
        let error = status_error(401, "");
        assert_eq!(error.kind, Kind::Key);
        assert_eq!(error.code, 401);
        // El mensaje nombra la variable, nunca el valor.
        assert!(error.message.contains("HERMES_API_KEY"), "{}", error.message);

        let error = status_error(409, r#"{"error":"approval_not_pending"}"#);
        assert_eq!(error.kind, Kind::Http);
        assert_eq!(error.message, "approval_not_pending");
    }

    // ── Contra un servidor de mentira ────────────────────────────────────────

    /// Servidor que escribe la respuesta y cierra. `chunks` se escriben de a uno
    /// para que el cliente tenga que rearmar los frames partidos.
    fn fake_stream(chunks: Vec<&'static str>) -> u16 {
        let listener = TcpListener::bind("127.0.0.1:0").expect("bind");
        let port = listener.local_addr().unwrap().port();
        std::thread::spawn(move || {
            if let Ok((mut socket, _)) = listener.accept() {
                let mut buf = [0u8; 4096];
                let _ = socket.read(&mut buf);
                let _ = socket.write_all(
                    b"HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n",
                );
                for chunk in chunks {
                    let _ = socket.write_all(chunk.as_bytes());
                    let _ = socket.flush();
                    std::thread::sleep(Duration::from_millis(15));
                }
            }
        });
        port
    }

    /// Un servidor que contesta una sola respuesta JSON y cierra.
    fn fake_json(status: &'static str, body: &'static str) -> u16 {
        let listener = TcpListener::bind("127.0.0.1:0").expect("bind");
        let port = listener.local_addr().unwrap().port();
        std::thread::spawn(move || {
            if let Ok((mut socket, _)) = listener.accept() {
                let mut buf = [0u8; 4096];
                let _ = socket.read(&mut buf);
                let response = format!(
                    "HTTP/1.1 {status}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
                    body.len()
                );
                let _ = socket.write_all(response.as_bytes());
            }
        });
        port
    }

    fn chat_for(port: u16) -> Chat {
        let target = Target::new(&format!("http://127.0.0.1:{port}"), "default", "tray-test");
        Chat::new(&target, "clave-de-prueba").expect("cliente")
    }

    #[tokio::test]
    async fn el_health_contesta_sin_auth() {
        let port = fake_json("200 OK", r#"{"status":"ok"}"#);
        chat_for(port).health().await.expect("health");
    }

    #[tokio::test]
    async fn un_health_caido_es_un_problema_de_red() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        drop(listener);
        let error = chat_for(port).health().await.expect_err("sin servidor");
        assert_eq!(error.kind, Kind::Offline);
        assert!(error.message.contains("127.0.0.1"), "{}", error.message);
    }

    #[tokio::test]
    async fn arrancar_un_run_devuelve_su_id() {
        let port = fake_json("200 OK", r#"{"run_id":"run_abc","status":"started"}"#);
        let run_id = chat_for(port).start_run("ping", "idem-1").await.expect("run");
        assert_eq!(run_id, "run_abc");
    }

    #[tokio::test]
    async fn un_run_sin_identificador_no_se_inventa() {
        let port = fake_json("200 OK", r#"{"status":"started"}"#);
        let error = chat_for(port).start_run("ping", "idem-1").await.expect_err("sin id");
        assert_eq!(error.kind, Kind::Http);
    }

    #[tokio::test]
    async fn el_estado_del_run_se_lee_y_un_estado_raro_no_es_terminal() {
        let port = fake_json("200 OK", r#"{"run_id":"run_abc","status":"waiting_for_approval"}"#);
        let status = chat_for(port).run_status("run_abc").await.expect("estado");
        assert_eq!(status, Status::WaitingForApproval);
        assert!(!status.is_terminal());
    }

    #[tokio::test]
    async fn el_pump_traduce_el_stream_hasta_el_final() {
        let port = fake_stream(vec![
            ": open\n\n",
            "id: 0\ndata: {\"event\":\"tool.progress\",\"tool_name\":\"_thinking\"}\n\n",
            "id: 1\ndata: {\"event\":\"tool.started\",\"tool_name\":\"poner_brillo\"}\n\ni",
            "d: 2\ndata: {\"event\":\"tool.completed\",\"tool_name\":\"poner_brillo\"}\n\n",
            "id: 3\ndata: {\"event\":\"assistant.delta\",\"delta\":\"Al \"}\n\n",
            "id: 4\ndata: {\"event\":\"assistant.delta\",\"delta\":\"25 %\"}\n\n",
            "id: 5\ndata: {\"event\":\"run.completed\",\"output\":\"Al 25 %\",\"partial\":false}\n\n",
        ]);
        let chat = chat_for(port);
        let mut seen: Vec<UiEvent> = Vec::new();
        pump(&chat, "run_abc", |event| seen.push(event), || false).await;
        assert_eq!(
            seen,
            vec![
                UiEvent::Thinking,
                UiEvent::Tool {
                    label: "poner_brillo".to_string()
                },
                UiEvent::ToolDone {
                    label: "poner_brillo".to_string()
                },
                UiEvent::Delta {
                    text: "Al ".to_string()
                },
                UiEvent::Delta {
                    text: "25 %".to_string()
                },
                UiEvent::Done {
                    text: "Al 25 %".to_string(),
                    partial: false,
                    interrupted: false,
                },
            ]
        );
    }

    #[tokio::test]
    async fn el_pump_se_corta_cuando_se_lo_piden() {
        let port = fake_stream(vec![
            "id: 0\ndata: {\"event\":\"tool.progress\",\"tool_name\":\"_thinking\"}\n\n",
            "id: 1\ndata: {\"event\":\"assistant.delta\",\"delta\":\"nunca llega\"}\n\n",
        ]);
        let chat = chat_for(port);
        let mut seen: Vec<UiEvent> = Vec::new();
        let mut calls = 0;
        pump(
            &chat,
            "run_abc",
            |event| seen.push(event),
            || {
                calls += 1;
                // Primer chequeo: seguimos. Después del primer evento: cortamos.
                calls > 2
            },
        )
        .await;
        assert_eq!(seen[0], UiEvent::Thinking);
        assert!(seen.len() < 3, "no debería haber llegado al delta: {seen:?}");
    }

    #[tokio::test]
    async fn un_run_que_ya_termino_no_se_reconecta_para_siempre() {
        // El stream contesta 404 y el run ya está completado: se informa una vez
        // y se sale, en vez de reintentar con backoff hasta el techo.
        let listener = TcpListener::bind("127.0.0.1:0").expect("bind");
        let port = listener.local_addr().unwrap().port();
        std::thread::spawn(move || {
            for _ in 0..4 {
                let Ok((mut socket, _)) = listener.accept() else {
                    return;
                };
                let mut buf = [0u8; 4096];
                let read = socket.read(&mut buf).unwrap_or(0);
                let request = String::from_utf8_lossy(&buf[..read]).to_string();
                let (status, body) = if request.contains("/events") {
                    ("404 Not Found", r#"{"error":"no such stream"}"#)
                } else {
                    ("200 OK", r#"{"run_id":"run_abc","status":"completed"}"#)
                };
                let response = format!(
                    "HTTP/1.1 {status}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
                    body.len()
                );
                let _ = socket.write_all(response.as_bytes());
            }
        });
        let chat = chat_for(port);
        let mut seen: Vec<UiEvent> = Vec::new();
        pump(&chat, "run_abc", |event| seen.push(event), || false).await;
        assert_eq!(
            seen,
            vec![UiEvent::Done {
                text: String::new(),
                partial: false,
                interrupted: true,
            }]
        );
    }
}
