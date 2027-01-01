# Chat de Sofía (Hermes) en la bandeja

Implementar la ventana de conversación de `design/hermes-chat/02-ventana-riel.html`
en el stack real del `tray_buddy`: segunda ventana Tauri, transporte HTTP propio
en Rust y streaming de eventos. El diseño es la especificación visual; la API

---

## Specs

### S1 — La ventana del artboard, en el stack real

> Implement the design artboard design/hermes-chat/02-ventana-riel.html
> Use the artboard as the visual spec: map its parts to the project's existing
> components and styles, and do not copy the artboard HTML verbatim.
> Take colors, typography, spacing, radius and shadows from design/system.md,
> the project's token source.

Consecuencia: el lenguaje visual sale de `design/system.md` §1 y del `:root` vivo
de `tray_buddy/ui/styles.css` (los mismos valores). Papel y tinta, bordes de 1px,
stickers planos, sin gradientes ni `box-shadow`, radio de ventana 16px.

### S2 — El titlebar es un componente universal

> Esto tiene que ser un componente universal en el buddy-tray

Consecuencia: la ventana del chat no inventa barra propia. Marca, punto de estado
y pin/minimizar/cerrar salen del mismo markup y las mismas reglas que el popover.
La identidad del perfil no vive en la barra de título.

### S3 — Perfiles navegables

> Entiendo que la API nos provee varios perfiles, sofi es la princopal pero capaz
> que podemos navegar entre los que existen

Consecuencia: el riel muestra el perfil activo y, cuando hay más de uno, deja
elegirlo. `POST /v1/runs` acepta `profile`; ningún endpoint del contrato publicado
lista los perfiles, así que la lista se compone con los perfiles configurados. Con
uno solo se dibuja como etiqueta, no como un desplegable con una opción: un control
que no hace nada es peor que ninguno.

### S4 — Sin explicaciones técnicas ni botones sin destino

> La API no lista runs ajenos: lo que arrancaste en la app de escritorio o por
> Telegram no aparece acá. → «saquemos esto»
> idempotencia por turno → «saquemos esto»
> un run activo por conversación → «saquemos esto»
> key 9f2c…7ab1 → «esto chau»
> Probar → «esto chau»
> Ajustes → «Esto no se a donde redirigiria»

Consecuencia: la UI no muestra el fingerprint de la key, ni notas sobre límites
del backend, ni botones sin acción. El pie del riel queda con estado y URL.

### S5 — Ciclo de vida de un run

> `POST /v1/runs` → `{"run_id": "run_…", "status": "started", "replayed": false}`
> Valores de `status`: `queued | running | waiting_for_approval | completed | failed | cancelled`.
> `waiting_for_approval` es el **único** estado que significa "hace falta un humano".

> No infieras fin de turno por silencio. Sólo `run.completed` / `run.failed` /
> `run.cancelled` cierran un turno.

> **"Está pensando" se detecta como `tool.progress` con `tool_name: "_thinking"`.**

### S6 — Herramientas y aprobaciones

> **Los args de tools no van a la UI.** Nombre + etiqueta propia ≤40 caracteres.

> **Renderizá los botones a partir de `choices` del evento**, nunca de una lista fija.
> Las variantes posibles son `[once,session,deny]`, `[once,session,always,deny]`
> (con `allow_permanent`) y `[once,deny]`.

> Errores: `409 approval_not_active` / `409 approval_not_pending` / `400 invalid_approval_choice`.

### S7 — Errores diferenciados, nunca un genérico

> Errores legibles: "no pude conectar con el backend en `<baseUrl>`" ≠ "la key es
> inválida (401)" ≠ "el run falló por X". No mostrar un genérico "error".

> `curl -sS -m 5 -o /dev/null -w '%{http_code}\n' $H/health   # 200 = path ok`
> `curl -sS -m 5 -o /dev/null -w '%{http_code}\n' $H/v1/models # 401 = key mal`
> Si `/health` da 200 pero `/v1/models` da 401, el problema es la key, no la red.

### S8 — La key y el transporte

> **Nunca la hardcodees en el código fuente, ni en el repo, ni en un commit.**
> En logs y mensajes de error, **jamás imprimir la key**.

> **Reconexión SSE con backoff exponencial** (1s, 2s, 4s… máx 30s) usando
> `Last-Event-ID`/`?last_seq=`.
> **Drenar el socket siempre.** Llega un `: keepalive` cada 10s.
> **Timeouts explícitos** en todas las llamadas: POST run 30s, health 5s, stop/approval 10s.

### S9 — Sesión propia, no la del dueño

> Para el tray: **un prefijo fijo tipo `tray-<uuid>` por instalación**, para que las
> pruebas no se mezclen con la conversación real del usuario en Desktop/Telegram.

### S10 — Reglas del repositorio

`make test` verde antes y después; ninguna dependencia nueva en el firmware; la
lógica que se puede aislar va a un archivo puro con test de host escrito primero;
un archivo, una responsabilidad; los errores son explícitos (`bool` o código, nunca
un string suelto).

---

## Tasks

- [x] **T1** — Transporte Hermes en `hermes.rs`: config, `/health`, `/v1/models`,
      `/v1/runs`, estado, stop y aprobación. Key sólo desde `HERMES_API_KEY`.
      Spec: S5, S6, S7, S8. Commit: (pendiente, el handoff no commitea)
- [x] **T2** — Decodificador SSE y mapeo de eventos a la UI, puros y con test de
      host escrito primero (frames partidos, keepalive, `_thinking`, `partial`).
      Spec: S5, S6.
- [x] **T3** — Ventana `chat` en Tauri: segunda ventana, ítem «Hablar con Sofía» en
      la bandeja, cerrar/perder foco sin arrastrar el popover.
      Spec: S1, S2.
- [x] **T4** — UI de la ventana: riel con perfil y sesiones, hilo, barra de
      aprobación con `choices[]`, redactor con Parar, estados de error.
      Spec: S1, S2, S3, S4, S6, S7.
- [x] **T5** — Tokens compartidos (`ui/tokens.css`) para que las dos ventanas no
      dupliquen `:root`.
      Spec: S1, S10.

---

## Log

**L1** — «Mira esto me manda SOFI / Como lo ves para integrarlo en el tray?
"C:\Users\Máximo Majorel\Downloads\tray-buddy-hermes-chat-integration.md"»

**L2** — «1.-La key lo podriamos poner en el env no?
2.- Arma un gentle design y vemos las propuestas
3 Mmm que me recomendas teniendo en cuenta que uso nginx proxy manager para el dominio de Hermes (sofi)»

Decisión: la key sale de `HERMES_API_KEY` del entorno del usuario (nunca de un
archivo del repo ni de `config.json`). El diseño se eligió entre tres artboards.
TLS: se implementa con `rustls` porque el servidor real vive detrás de NPM.

**L3** — «Implement the design artboard design/hermes-chat/02-ventana-riel.html»

Alcance: la ventana del artboard end-to-end sobre el contrato verificado del
documento de Sofía. Queda pendiente y fuera de esta unidad: verificación contra el
servidor real (no hay key en esta sesión), listado de perfiles (ningún endpoint
publicado) y la decisión de persistir la conversación del lado del servidor.

**L4** — «Bien y la api key de hermes la metemos en el .env entonces al final?»

No. El `.env` de este repo no es el entorno de la app: es la entrada de
`tools/gen_admin_defaults.py`, que genera `admin_seed.h` y se compila dentro del
firmware. Además el tray corre instalado en `%LOCALAPPDATA%\Buddy\` y no tiene ese
archivo al lado. La key va en el entorno **de usuario** de Windows
(`setx HERMES_API_KEY "..."`, sin `/M`), que es lo que `hermes::key_from_env()`
lee y lo único que existe cuando la app arranca con Windows. Si algún día se quiere
poner desde una UI, va a DPAPI o al Administrador de credenciales, nunca a
`config.json`.
**L5** — Implementación cerrada en cinco unidades. `hermes.rs` (transporte, decoder
SSE, mapeo de eventos, clasificación de errores) con 29 tests de host; cableado de
la ventana y los siete comandos `invoke`; la UI (`chat.html`/`chat.js`/`chat.css`)
mapeada sobre el titlebar y los tokens que ya existían; `ui/tokens.css` como único
`:root` (el popover quedó byte-idéntico: el diff de `styles.css` es de sólo 25
líneas borradas y el bloque es igual a `HEAD`).

Dos correcciones a lo delegado. **Carrera de `chat_send`**: chequeaba "¿hay un turno
corriendo?", esperaba la red y recién después reservaba, así que dos `invoke` en el
mismo tick arrancaban dos agentes en el homelab; ahora la reserva va antes del
`await`. **Perfil sin destino**: el desplegable del riel cambiaba una etiqueta local
y nunca llegaba a `POST /v1/runs`; ahora `chat_send` acepta `profile`, se filtra con
`sanitize_profile` y `hermes::Chat` manda el perfil del `Target` en el cuerpo del
run.

Verificación: `cargo test` 86 verdes, `make test` 45 verdes (incluye `web_assets.h`
sin problemas), render de la ventana por `tools/preview.js chat` y del popover en
520x820 sin regresión. **Pendiente y no verificado**: el primer turno contra el
servidor real, que necesita `HERMES_API_KEY` en el entorno y no existe en la sesión
de desarrollo.
