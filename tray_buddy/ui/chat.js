// Sofía · ventana de conversación.
//
// Sin lógica de red acá a propósito (AGENTS.md #10): Rust hace el HTTP y el
// streaming, y esta capa sólo llama `invoke`/`listen` y pinta. Cada
// conversación es una sesión propia (`tray-` + 8 hex) para no mezclarse con la
// sesión del dueño en Desktop o Telegram (S9).
//
// Estados de una conversación: `empty` (sin turno), `running`, `waiting`
// (aprobación pendiente: el único estado que pide un humano), `done` y
// `failed`. El hilo pinta lo que llega por `buddy://chat`; nunca infiere el fin
// de un turno por silencio (S5).

const tauri = window.__TAURI__ ?? null;
const invoke = tauri?.core?.invoke ?? null;
const listen = tauri?.event?.listen ?? null;

// Abrir `ui/chat.html` directo en un navegador es la forma de iterar el diseño
// sin compilar Rust; ahí no existe la API de Tauri y la cáscara no rompe.
const win =
  tauri?.window?.getCurrentWindow?.() ?? {
    hide() {},
    setAlwaysOnTop: () => Promise.resolve(),
  };

const CHAT_EVENT = "buddy://chat";
const SESSION_PREFIX = "tray-";
const SESSION_BYTES = 4;
const TITLE_MAX = 40;
const SCROLL_SLACK = 24;

const HEX = "0123456789abcdef";

/** Último `chat_state`. La key no vive acá ni en ningún lado del frontend. */
let chat = {
  configured: false,
  baseUrl: "",
  profile: "",
  profiles: [],
  pinned: false,
  pendingApproval: null,
};

/** Perfil elegido para el próximo run (el servidor es el que manda). */
let profile = "";
/** Si `/health` contestó: el punto del titlebar sale de esto, no del optimismo. */
let online = false;

/** Conversaciones de esta ventana, en memoria: la API no lista runs ajenos. */
let conversations = [];
/** La única que puede mandar mensajes. */
let activeId = null;
/** La que se está mirando. */
let selectedId = null;
/** Run en curso: `{ convId, runId, msg, el }`. Uno por vez. */
let run = null;
/** `chat_stop` en vuelo: el botón dice que está parando. */
let stopping = false;

const $ = (id) => document.getElementById(id);

// ── utilidades ──────────────────────────────────────────────────────────────

function el(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}

function hhmm(date = new Date()) {
  return `${String(date.getHours()).padStart(2, "0")}:${String(date.getMinutes()).padStart(2, "0")}`;
}

function clip(text) {
  return text.replace(/\s+/g, " ").trim().slice(0, TITLE_MAX);
}

/**
 * `tray-` + 8 hex en minúscula. Lo genera el cliente a propósito: sin eso dos
 * conversaciones del tray entrarían en la misma sesión del servidor.
 */
function newSessionId() {
  const bytes = new Uint8Array(SESSION_BYTES);
  const source = globalThis.crypto;
  if (source?.getRandomValues) source.getRandomValues(bytes);
  else for (let i = 0; i < bytes.length; i += 1) bytes[i] = Math.floor(Math.random() * 256);
  let id = "";
  for (const byte of bytes) id += HEX[byte >> 4] + HEX[byte & 0x0f];
  return SESSION_PREFIX + id;
}

/** Normaliza el rechazo de un comando: puede llegar como objeto o como texto. */
function chatError(error) {
  let data = error;
  if (typeof error === "string") {
    try {
      data = JSON.parse(error);
    } catch {
      data = { message: error };
    }
  }
  return {
    kind: data?.kind ?? "",
    code: data?.code ?? "",
    message: data?.message ?? (typeof data === "string" ? data : ""),
  };
}

/**
 * Los errores no se funden en un "error" genérico (S7): cada `kind` del
 * contrato tiene su propia superficie y su propio texto.
 */
function describeError(error) {
  const err = chatError(error);
  const where = chat.baseUrl || "la dirección configurada";
  switch (err.kind) {
    case "not_configured":
      return {
        kind: "setup",
        title: "Falta la dirección de Sofía",
        hint: "Se configura en esta ventana; no se guarda en ningún archivo del repo.",
      };
    case "offline":
    case "timeout":
      return {
        kind: "net",
        title: `No pude conectar con Sofía en ${where}`,
        hint: "El equipo Buddy puede estar bien: lo que no responde es el backend de Sofía.",
      };
    case "key":
      return {
        kind: "key",
        title: "La key fue rechazada (401)",
        hint: "Revisá HERMES_API_KEY en el entorno de la app.",
      };
    case "no_key":
      return {
        kind: "key",
        title: "Falta HERMES_API_KEY en el entorno",
        hint: "La app la lee del entorno: no se escribe acá ni se guarda en ningún archivo.",
      };
    case "run_failed":
      return { kind: "run", title: err.message || "El run falló", hint: "" };
    default:
      return {
        kind: "run",
        title: err.message || "No se pudo completar el pedido",
        hint: err.code ? `código ${err.code}` : "",
      };
  }
}

function conversation(id) {
  return conversations.find((item) => item.id === id) ?? null;
}

function active() {
  return conversation(activeId);
}

function selected() {
  return conversation(selectedId);
}

// ── conversaciones ──────────────────────────────────────────────────────────

function newConversation() {
  const conv = {
    id: newSessionId(),
    title: "Conversación nueva",
    phase: "empty",
    messages: [],
    approval: null,
    notice: null,
    reconnecting: false,
    time: hhmm(),
  };
  conversations.unshift(conv);
  activeId = conv.id;
  selectedId = conv.id;
  return conv;
}

/** Un run activo no se abandona desde el riel: "Nueva" espera a que termine. */
function canStartConversation() {
  return Boolean(invoke) && chat.configured && run === null && !stopping;
}

function startConversation() {
  if (!canStartConversation()) return;
  newConversation();
  renderAll();
  $("chatInput").focus();
}

function selectConversation(id) {
  if (!conversation(id)) return;
  selectedId = id;
  renderAll();
}

// ── estado de las piezas ────────────────────────────────────────────────────

function phaseWord(conv) {
  switch (conv.phase) {
    case "waiting":
      return "te espera";
    case "running":
      return "corriendo";
    case "done":
      return "listo";
    case "failed":
      return "falló";
    default:
      return "nueva";
  }
}

function slotClass(conv) {
  switch (conv.phase) {
    case "waiting":
      return "is-waiting";
    case "running":
      return "is-running";
    case "done":
      return "is-done";
    case "failed":
      return "is-failed";
    default:
      return "";
  }
}

/** El estado del run. `aria-live` está en el HTML: acá sólo se elige el texto. */
function stateOf(conv) {
  if (!chat.configured) return { text: "sin configurar", pulse: false };
  if (!conv) return { text: "sin conversación", pulse: false };
  if (conv.reconnecting) return { text: "reconectando…", pulse: true };
  switch (conv.phase) {
    case "waiting":
      return { text: "esperando aprobación", pulse: true };
    case "running":
      return { text: "Sofía está pensando…", pulse: true };
    case "failed":
      return { text: "falló", pulse: false };
    case "done":
      return { text: "listo", pulse: false };
    default:
      return { text: "esperando tu mensaje", pulse: false };
  }
}

/**
 * Una sola línea que explica por qué el redactor está bloqueado. Si devuelve
 * vacío, se puede escribir.
 */
function composerBlockReason(conv) {
  if (!invoke) return "Esta ventana necesita la app: no hay a quién pedirle el envío.";
  if (!chat.configured) return "Falta la dirección de Sofía.";
  if (!conv) return "Empezá una conversación con «Nueva».";
  if (conv.id !== activeId) return "Estás viendo otra conversación; sólo la activa recibe mensajes.";
  if (conv.phase === "running") return "Sofía está trabajando: esperá el turno o usá Parar.";
  if (conv.phase === "waiting") return "El run está frenado esperando tu permiso.";
  if (conv.phase === "done") return "Este turno terminó: «Nueva» abre otra conversación.";
  if (conv.phase === "failed") return "Este turno falló: «Nueva» abre otra conversación.";
  return "";
}

function canCompose() {
  return composerBlockReason(selected()) === "";
}

// ── pintura ─────────────────────────────────────────────────────────────────

function renderTitlebar() {
  const head = $("winStatus");
  const up = chat.configured && online;
  head.dataset.online = up ? "true" : "false";
  $("winStatusText").textContent = !chat.configured
    ? "sin configurar"
    : up
      ? "conectado"
      : "sin conexión";
}

function renderProfile() {
  const profiles = chat.profiles;
  const name = $("profileName");
  const picker = $("profileSelect");
  picker.textContent = "";

  // Un desplegable con una sola opción es una mentira: con un perfil se dibuja
  // la etiqueta y con varios, el control de verdad. El elegido se aplica al
  // próximo run, así que se puede cambiar mientras corre el actual.
  if (profiles.length > 1) {
    name.hidden = true;
    name.textContent = "";
    picker.hidden = false;
    profiles.forEach((id) => {
      const option = el("option", null, id);
      option.value = id;
      option.selected = id === profile;
      picker.appendChild(option);
    });
    return;
  }

  picker.hidden = true;
  name.hidden = false;
  name.textContent = profiles[0] ?? (chat.profile || "sin perfil");
}

function renderRail() {
  $("conn").dataset.online = chat.configured && online ? "true" : "false";
  $("connText").textContent = !chat.configured
    ? "sin configurar"
    : online
      ? "conectado"
      : "sin conexión";
  $("connUrl").textContent = chat.baseUrl || "—";

  $("btnNew").disabled = !canStartConversation();

  const host = $("slots");
  host.textContent = "";
  conversations.forEach((conv) => {
    const button = el("button", `slot ${slotClass(conv)}`.trim());
    button.type = "button";
    button.setAttribute("aria-current", conv.id === selectedId ? "true" : "false");

    const top = el("span", "top");
    const pin = el("span", "pin");
    pin.setAttribute("aria-hidden", "true");
    top.append(pin, el("b", null, conv.title));

    const meta = el("span", "meta");
    meta.append(el("span", "t", conv.time));
    const word = el("span", conv.phase === "waiting" ? "wait" : null, phaseWord(conv));
    meta.append(word);

    button.append(top, meta);
    button.addEventListener("click", () => selectConversation(conv.id));

    const item = el("li");
    item.appendChild(button);
    host.appendChild(item);
  });
}

function messageNode(conv, msg) {
  const wrap = el("div", msg.role === "me" ? "msg me" : "msg");

  const avatar = el("span", "avatar");
  avatar.setAttribute("aria-hidden", "true");
  if (msg.role === "me") {
    avatar.textContent = "M";
  } else {
    const eyes = el("span", "eyes");
    eyes.append(el("i"), el("i"));
    avatar.appendChild(eyes);
  }

  const col = el("div", "col");
  const who = el("p", "who");
  who.appendChild(document.createTextNode(msg.role === "me" ? "Vos" : "Sofía"));
  if (msg.role !== "me" && msg.profile) who.appendChild(el("span", "tag", msg.profile));
  who.appendChild(el("time", null, msg.time ?? ""));

  const text = el("p", "text", msg.text ?? "");
  col.append(who, text);

  // Chips de herramientas: SÓLO el nombre. Ni argumentos, ni comandos, ni
  // rutas, ni contenido de archivos (S6).
  if (msg.tools?.length) {
    const tools = el("div", "tools");
    msg.tools.forEach((tool) => {
      const chip = el("span", tool.done ? "tool is-done" : "tool");
      const mark = el("span", "mark");
      mark.setAttribute("aria-hidden", "true");
      chip.append(mark, document.createTextNode(tool.label));
      tools.appendChild(chip);
    });
    col.appendChild(tools);
  }

  msg.notes?.forEach((note) => col.appendChild(el("p", "note", note)));

  if (run && run.convId === conv.id && run.msg === msg) run.el = text;

  wrap.append(avatar, col);
  return wrap;
}

function noticeNode(notice) {
  const box = el("div", "notice");
  box.dataset.kind = notice.kind ?? "run";
  box.setAttribute("role", "alert");
  box.appendChild(el("b", null, notice.title ?? ""));
  if (notice.hint) box.appendChild(el("span", null, notice.hint));
  return box;
}

function isAtBottom(host) {
  return host.scrollHeight - host.scrollTop - host.clientHeight < SCROLL_SLACK;
}

function renderThread() {
  const conv = selected();
  const thread = $("thread");
  $("talkTitle").textContent = conv ? conv.title : "Sofía";

  // Se reconstruye el hilo entero, pero el autoscroll sólo sigue si el dueño ya
  // estaba abajo: leer el principio no puede saltar al final solo.
  const follow = isAtBottom(thread);
  if (run) run.el = null;
  thread.textContent = "";

  if (!chat.configured) {
    thread.hidden = true;
    return;
  }
  thread.hidden = false;

  if (!conv) {
    thread.appendChild(el("p", "thread-empty", "Todavía no hay conversación. «Nueva» abre una."));
    return;
  }
  if (conv.messages.length === 0) {
    thread.appendChild(
      el("p", "thread-empty", "Escribile a Sofía: la conversación arranca con tu primer mensaje."),
    );
  }
  conv.messages.forEach((msg) => thread.appendChild(messageNode(conv, msg)));
  if (conv.notice) thread.appendChild(noticeNode(conv.notice));

  if (follow) thread.scrollTop = thread.scrollHeight;
}

function renderState() {
  const state = stateOf(selected());
  $("runStateText").textContent = state.text;
  $("runPulse").hidden = !state.pulse;
}

function renderApproval() {
  const bar = $("approval");
  const conv = selected();
  const approval = chat.configured ? conv?.approval : null;
  if (!approval || !conv || conv.id !== selectedId) {
    bar.hidden = true;
    return;
  }
  bar.hidden = false;
  $("apCommand").textContent = approval.command || "";
  $("apErr").hidden = true;

  // Los botones salen de `choices[]` del evento, nunca de una lista fija: las
  // variantes válidas las decide el servidor (S6).
  const host = $("apChoices");
  host.textContent = "";
  approval.choices.forEach((choice, index) => {
    const token = choice?.token ?? "";
    const button = el("button", null, choice?.label ?? token);
    button.type = "button";
    // Primero el peso de la opción que avanza y el del "no"; si el "no" es la
    // primera, gana el rojo.
    if (token === "deny") button.className = "no";
    else if (index === 0) button.className = "go";
    button.addEventListener("click", () => approve(token));
    host.appendChild(button);
  });
}

function renderComposer() {
  const conv = selected();
  const block = composerBlockReason(conv);
  const busy = run !== null;

  $("chatInput").disabled = block !== "";
  $("btnSend").disabled = block !== "" || busy;
  $("btnStop").hidden = !busy;
  $("btnStop").disabled = !busy || stopping;
  $("btnStop").textContent = stopping ? "Parando…" : "Parar";

  const note = $("composerNote");
  note.textContent = block;
  note.hidden = block === "";
}

function renderConnect() {
  $("connect").hidden = Boolean(chat.configured);
  $("composer").hidden = !chat.configured;
  if (!chat.configured && !$("connectAddr").value && chat.baseUrl) {
    $("connectAddr").value = chat.baseUrl;
  }
}

function renderAll() {
  renderTitlebar();
  renderProfile();
  renderRail();
  renderThread();
  renderState();
  renderApproval();
  renderComposer();
  renderConnect();
}

// ── eventos del run ─────────────────────────────────────────────────────────

/** El mensaje vivo de Sofía: el que `delta`/`text` van llenando. */
function liveMessage(conv) {
  if (!run || run.convId !== conv.id) return null;
  if (!run.msg) {
    run.msg = { role: "sofia", text: "", tools: [], notes: [], time: hhmm(), profile };
    conv.messages.push(run.msg);
  }
  return run.msg;
}

function finishRun() {
  run = null;
  stopping = false;
}

function lastSofia(conv) {
  for (let i = conv.messages.length - 1; i >= 0; i -= 1) {
    if (conv.messages[i].role === "sofia") return conv.messages[i];
  }
  return null;
}

/** Los eventos que sólo tienen sentido con un run vivo. */
const RUN_KINDS = [
  "thinking",
  "tool",
  "tool_done",
  "delta",
  "text",
  "approval",
  "disconnected",
];

function onChatEvent(raw) {
  const payload = raw?.payload ?? raw ?? {};
  const conv = run ? conversation(run.convId) : selected();
  if (!conv) return;
  // Los eventos del backend no traen sesión: pertenecen al run vivo, que es uno
  // solo y es el de esta ventana. Un evento de cierre que llega sin run local
  // no abre uno nuevo: dejaría el redactor bloqueado por un turno que ya
  // terminó.
  if (!run && RUN_KINDS.includes(payload.kind)) {
    run = { convId: conv.id, runId: null, msg: null, el: null };
  }
  conv.reconnecting = false;

  switch (payload.kind) {
    case "thinking": {
      conv.phase = "running";
      conv.notice = null;
      renderAll();
      break;
    }
    case "tool": {
      conv.phase = "running";
      const msg = liveMessage(conv);
      msg.tools.push({ label: String(payload.label ?? ""), done: false });
      renderAll();
      break;
    }
    case "tool_done": {
      const msg = run?.msg;
      if (msg) {
        const done = msg.tools.find((tool) => !tool.done && tool.label === payload.label);
        const fallback = done ?? msg.tools.find((tool) => !tool.done);
        if (fallback) fallback.done = true;
      }
      renderAll();
      break;
    }
    case "delta": {
      conv.phase = "running";
      const msg = liveMessage(conv);
      msg.text += payload.text ?? "";
      // Mientras se mira esta conversación se toca sólo la burbuja viva: un
      // redibujado por token haría parpadear el hilo entero.
      if (run.el && run.convId === selectedId) {
        run.el.textContent = msg.text;
        const thread = $("thread");
        if (isAtBottom(thread)) thread.scrollTop = thread.scrollHeight;
        renderState();
      } else {
        renderAll();
      }
      break;
    }
    case "text": {
      conv.phase = "running";
      const msg = liveMessage(conv);
      msg.text = payload.text ?? "";
      renderAll();
      break;
    }
    case "approval": {
      conv.phase = "waiting";
      conv.approval = {
        command: payload.command ?? "",
        choices: Array.isArray(payload.choices) ? payload.choices : [],
      };
      renderAll();
      break;
    }
    case "done": {
      const msg = liveMessage(conv);
      if (!msg) {
        conv.phase = "done";
        conv.approval = null;
        finishRun();
        renderAll();
        break;
      }
      if (payload.text) msg.text = payload.text;
      if (!msg.text) msg.text = "No quedó texto de la respuesta.";
      // Un corte no se dice en voz baja ni se esconde: si el turno terminó
      // antes, la burbuja lo dice.
      if (payload.partial || payload.interrupted) {
        msg.notes.push("se cortó antes de terminar");
      }
      conv.phase = "done";
      conv.approval = null;
      finishRun();
      renderAll();
      break;
    }
    case "failed": {
      if (run?.msg && !run.msg.text) {
        const index = conv.messages.indexOf(run.msg);
        if (index >= 0) conv.messages.splice(index, 1);
      }
      conv.phase = "failed";
      conv.approval = null;
      conv.notice = { kind: "run", title: payload.message || "El run falló", hint: "" };
      finishRun();
      renderAll();
      break;
    }
    case "cancelled": {
      const msg = run?.msg;
      if (msg && !msg.text) msg.text = "Cancelado.";
      if (msg) msg.notes.push("lo cancelaste antes de que terminara");
      conv.phase = "done";
      conv.approval = null;
      finishRun();
      renderAll();
      break;
    }
    case "truncated": {
      const msg = run?.msg ?? lastSofia(conv);
      if (msg) msg.notes.push("se perdió parte de la respuesta");
      renderAll();
      break;
    }
    case "disconnected": {
      conv.reconnecting = true;
      conv.notice = {
        kind: "net",
        title: "Se cortó la conexión con Sofía",
        hint: payload.message || "Reintentando; el turno sigue vivo del otro lado.",
      };
      renderAll();
      break;
    }
    default:
      break;
  }
}

// ── acciones ────────────────────────────────────────────────────────────────

async function send(event) {
  event.preventDefault();
  if (!invoke || !canCompose()) return;
  const conv = active();
  const field = $("chatInput");
  const text = field.value.trim();
  if (!conv || !text) return;

  field.value = "";
  if (conv.messages.length === 0) conv.title = clip(text) || "Conversación nueva";
  conv.messages.push({ role: "me", text, tools: [], notes: [], time: hhmm() });
  conv.phase = "running";
  conv.notice = null;
  conv.approval = null;
  run = { convId: conv.id, runId: null, msg: null, el: null };
  renderAll();

  try {
    const result = await invoke("chat_send", { text, sessionId: conv.id, profile });
    if (run && run.convId === conv.id) run.runId = result?.runId ?? null;
  } catch (error) {
    run = null;
    conv.phase = "failed";
    conv.notice = describeError(error);
    renderAll();
  }
}

async function stop() {
  if (!invoke || !run || stopping) return;
  stopping = true;
  renderComposer();
  try {
    await invoke("chat_stop");
  } catch (error) {
    stopping = false;
    const conv = run ? conversation(run.convId) : null;
    if (conv) conv.notice = describeError(error);
  }
  stopping = false;
  renderAll();
}

async function approve(token) {
  if (!invoke) return;
  const conv = selected();
  if (!conv?.approval) return;
  $("apChoices")
    .querySelectorAll("button")
    .forEach((button) => {
      button.disabled = true;
    });
  $("apErr").hidden = true;
  try {
    await invoke("chat_approve", { choice: token });
    conv.approval = null;
    conv.phase = "running";
    renderAll();
  } catch (error) {
    // 409 approval_not_active / 400 invalid_approval_choice: el texto del
    // servidor, tal cual, en la misma barra que el pedido.
    $("apErr").textContent = chatError(error).message || "No se pudo resolver el permiso";
    $("apErr").hidden = false;
    $("apChoices")
      .querySelectorAll("button")
      .forEach((button) => {
        button.disabled = false;
      });
  }
}

// ── conexión ────────────────────────────────────────────────────────────────

function showConnectError(message) {
  const box = $("connectErr");
  box.textContent = message;
  box.hidden = false;
}

async function connect(event) {
  event.preventDefault();
  if (!invoke) return;
  const address = $("connectAddr").value.trim();
  if (!address) {
    showConnectError("Falta la dirección de Sofía");
    return;
  }
  const go = $("connectGo");
  go.disabled = true;
  go.textContent = "Conectando…";
  $("connectErr").hidden = true;
  try {
    const state = await invoke("chat_connect", { address });
    chat = { ...chat, ...(state ?? {}), configured: state?.configured ?? true };
    applyState();
    await probeHealth();
  } catch (error) {
    // El texto del transporte se muestra tal cual: es el único que sabe si fue
    // la red, la key o el TLS.
    showConnectError(chatError(error).message || describeError(error).title);
    renderAll();
  } finally {
    go.disabled = false;
    go.textContent = "Conectar";
  }
}

function probeOk(probe) {
  if (!probe) return false;
  const health = probe.health;
  return health === true || health === "ok" || health === "200" || health === 200;
}

async function probeHealth() {
  if (!invoke) return;
  try {
    online = probeOk(await invoke("chat_probe"));
  } catch {
    online = false;
  }
  renderAll();
}

function applyState() {
  chat.profiles = Array.isArray(chat.profiles) ? chat.profiles.filter(Boolean) : [];
  profile = chat.profile || chat.profiles[0] || "";
  $("btnPin").setAttribute("aria-pressed", chat.pinned ? "true" : "false");
  win.setAlwaysOnTop?.(Boolean(chat.pinned));
  if (chat.configured && conversations.length === 0) {
    const conv = newConversation();
    // El servidor puede tener una aprobación pendiente de antes de abrir esta
    // ventana. Los `choices` llegan por el stream, así que la barra aparece
    // recién con el evento; lo que sí se sabe desde el arranque es que el run
    // está frenado, y el riel no puede ocultarlo.
    if (chat.pendingApproval) conv.phase = "waiting";
  }
  online = false;
  renderAll();
}

async function loadState() {
  if (!invoke) {
    renderAll();
    return;
  }
  let failure = "";
  try {
    const state = await invoke("chat_state");
    chat = { ...chat, ...(state ?? {}) };
  } catch (error) {
    // Sin estado no hay a quién hablarle: arranca en "sin configurar" y el
    // motivo se dice en el formulario de dirección, no en un genérico.
    chat = { ...chat, configured: false };
    failure = chatError(error).message || "No pude leer el estado de la conexión";
  }
  applyState();
  if (failure) showConnectError(failure);
  if (chat.configured) await probeHealth();
}

// ── cableado ────────────────────────────────────────────────────────────────

function wireCaption() {
  $("btnHide").addEventListener("click", () => win.hide());
  $("btnClose").addEventListener("click", () => win.hide());

  // El pin lo decide el proceso principal: acá se manda y se pinta lo que
  // contestó, no un recuerdo local.
  const pin = $("btnPin");
  pin.addEventListener("click", async () => {
    const pinned = pin.getAttribute("aria-pressed") !== "true";
    pin.setAttribute("aria-pressed", pinned ? "true" : "false");
    if (!invoke) return;
    try {
      const saved = await invoke("chat_pin", { pinned });
      const value = typeof saved === "object" && saved !== null ? saved.pinned : saved;
      pin.setAttribute("aria-pressed", value ? "true" : "false");
    } catch (error) {
      // Un pin que no fija nada es peor que no tenerlo: vuelve a donde estaba.
      pin.setAttribute("aria-pressed", pinned ? "false" : "true");
      const conv = selected() ?? active();
      if (conv) conv.notice = describeError(error);
      renderAll();
    }
  });

  // Escape esconde la ventana: es la salida de una ventana sin decoración.
  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape") win.hide();
  });
}

function wireRail() {
  $("btnNew").addEventListener("click", startConversation);
  $("profileSelect").addEventListener("change", (event) => {
    // Perfil del próximo run. La lista sale de la configuración: ningún
    // endpoint publica los perfiles.
    profile = event.target.value;
    renderAll();
  });
}

function wireComposer() {
  $("chatForm").addEventListener("submit", send);
  $("btnStop").addEventListener("click", stop);
  $("chatInput").addEventListener("keydown", (event) => {
    // Enter manda; Shift+Enter hace un salto de línea.
    if (event.key === "Enter" && !event.shiftKey) {
      event.preventDefault();
      $("chatForm").requestSubmit();
    }
  });
}

function wireConnect() {
  $("connectForm").addEventListener("submit", connect);
}

async function boot() {
  wireCaption();
  wireRail();
  wireComposer();
  wireConnect();
  // Un solo `listen`, al arrancar: los eventos del run son del run vivo.
  listen?.(CHAT_EVENT, onChatEvent);
  renderAll();
  await loadState();
}

boot();
