// Buddy · popover de bandeja.
//
// Sin lógica de red acá a propósito (S12): el equipo no manda CORS, así que todo
// HTTP lo hace Rust (`src-tauri/src/api.rs`) y esta capa sólo llama `invoke` y
// pinta. El equipo es la única fuente de verdad (S10): no hay contadores propios,
// no se guardan tokens de Spotify ni de Calendar, y sin conexión se dice en vez
// de inventar.

const tauri = window.__TAURI__ ?? null;
const invoke = tauri?.core?.invoke ?? null;
const listen = tauri?.event?.listen ?? null;

// Abrir `ui/index.html` directo en un navegador es la forma de iterar el diseño
// sin compilar Rust; ahí no existe la API de Tauri y esta cáscara mantiene el
// popover usable (los botones no hacen nada, pero no rompen).
const win =
  tauri?.window?.getCurrentWindow?.() ?? {
    hide() {},
    setAlwaysOnTop: () => Promise.resolve(),
  };

// Los nombres de fábrica del firmware, para que el popover tenga algo que pintar
// en el primer frame. Los reales llegan de `GET /api/status` y los puede haber
// editado el dueño desde el panel.
const FALLBACK_SCREENS = [
  { name: "Red", icon: '<circle cx="12" cy="12" r="8"/><path d="M4 12h16M12 4v16"/>' },
  { name: "Música", icon: '<path d="M9 18V6l10-2v12"/><circle cx="7" cy="18" r="2"/><circle cx="17" cy="16" r="2"/>' },
  { name: "Sofía", icon: '<path d="M5 12a7 7 0 0114 0"/><circle cx="9" cy="14" r="1"/><circle cx="15" cy="14" r="1"/>' },
  { name: "Config", icon: '<circle cx="12" cy="12" r="3"/><path d="M12 3v3M12 18v3M3 12h3M18 12h3"/>' },
];

/** Último `GET /api/status` y cuándo llegó. */
let status = null;
let selectedMinutes = 25;
let connection = null;
let wizardOpen = false;
/** Estado del buscador mDNS del wizard: idle | searching | found | none | cancelled. */
let wizardScan = "idle";
let wizardFound = [];
let wizardSelected = 0;
/** Generación de la búsqueda: una respuesta vieja no pisa el estado actual. */
let wizardScanSeq = 0;
let calendarAsksSession = false;
/** Último `GET /api/calendar`: la agenda lo usa para las palabras de S6. */
let lastCalendar = null;
/** Último `GET /api/calendar/events`: la vista de mes usa su `tz` y su
 *  `dayStart` para saber qué mes es "hoy" sin preguntarle al reloj del PC. */
let lastEvents = null;
/** Si el popover está agrandado (S5). Lo manda el backend, no se adivina. */
let popoverExpanded = false;

const $ = (id) => document.getElementById(id);

// ── conexión ────────────────────────────────────────────────────────────────

function setOnline(online, label, addr) {
  const head = $("winStatus");
  head.dataset.online = online ? "true" : "false";
  $("winStatusText").textContent = label;

  const pill = $("connPill");
  pill.classList.toggle("online", online);
  pill.classList.toggle("offline", !online);
  $("connText").textContent = label;
  $("connAddr").textContent = addr || "—";
}

/** Las tres tarjetas del popover, que se ocultan mientras el asistente manda. */
function sections() {
  return Array.from(document.querySelectorAll(".body > section:not(.wizard)"));
}

function openWizard() {
  wizardOpen = true;
  // Se ocultan, no se tapan: un formulario encima de botones vivos invita a
  // tocar lo que hay detrás y a ver la UI vieja a través de los bordes.
  sections().forEach((section) => {
    section.hidden = true;
  });
  // El pie también: sin conexión validada, "Panel" no lleva a ningún lado y la
  // píldora de estado repetiría lo que el formulario ya dice.
  document.querySelector(".foot").hidden = true;
  $("wizard").hidden = false;
  $("wizErr").hidden = true;
  // El botón de cancelar sólo tiene sentido si ya hay un equipo guardado: en el
  // primer arranque no hay a dónde volver.
  $("wizCancel").hidden = !connection;
  if (connection) {
    $("wizAddr").value = connection.host;
    $("wizPort").value = connection.port === 80 ? "" : String(connection.port);
  } else {
    $("wizAddr").value = "";
    $("wizPort").value = "";
  }
  setManualOpen(false);
  startDiscovery();
}

function closeWizard() {
  // Cualquier búsqueda en vuelo queda vieja: si contesta después, se ignora.
  wizardScanSeq++;
  wizardOpen = false;
  $("wizard").hidden = true;
  sections().forEach((section) => {
    section.hidden = false;
  });
  document.querySelector(".foot").hidden = false;
}

function wizError(message) {
  const box = $("wizErr");
  box.textContent = message;
  box.hidden = false;
}

// ── detección del Buddy (mDNS) ──────────────────────────────────────────────

function setManualOpen(open) {
  $("manualToggle").setAttribute("aria-expanded", open ? "true" : "false");
  $("manualForm").hidden = !open;
  // La ayuda de la IPv4 es del estado "nada encontrado" (03): con equipos
  // encontrados el diseño no la muestra.
  $("manualHelp").hidden = !open || wizardScan === "found";
}

function renderWizardDevices() {
  const list = $("scanDevices");
  list.textContent = "";
  wizardFound.forEach((buddy, index) => {
    const pressed = index === wizardSelected;
    const row = document.createElement("button");
    row.type = "button";
    row.className = "device";
    row.setAttribute("aria-pressed", pressed ? "true" : "false");
    const face = document.createElement("span");
    face.className = "mini-face";
    face.setAttribute("aria-hidden", "true");
    face.innerHTML = "<i></i><i></i>";
    const main = document.createElement("span");
    main.className = "device-main";
    const name = document.createElement("b");
    name.textContent = buddy.name;
    const detail = document.createElement("small");
    detail.textContent =
      buddy.host + " · :" + buddy.port + (buddy.mac ? " · " + buddy.mac : "");
    main.appendChild(name);
    main.appendChild(detail);
    row.appendChild(face);
    row.appendChild(main);
    if (pressed) {
      const pill = document.createElement("span");
      pill.className = "device-pill";
      pill.textContent = "En tu red";
      row.appendChild(pill);
    }
    row.addEventListener("click", () => {
      wizardSelected = index;
      renderWizardDevices();
    });
    list.appendChild(row);
  });
}

function renderWizardScan() {
  const searching = wizardScan === "searching";
  const found = wizardScan === "found";
  $("scanTrack").hidden = !searching;
  $("scanCancel").hidden = !searching;
  $("scanConnect").hidden = !found;
  $("scanRetry").hidden = wizardScan !== "none" && wizardScan !== "cancelled";
  $("scanDevices").hidden = !found;
  const title = $("scanTitle");
  title.classList.toggle("scan-dots", searching);
  if (searching) {
    title.textContent = "Buscando en tu red";
    $("scanSub").textContent = "Suele tardar unos segundos.";
    $("scanDevices").textContent = "";
  } else if (found) {
    title.textContent = "Encontré " + wizardFound.length + " en tu red";
    $("scanSub").textContent = "Elegí cuál es el tuyo.";
    renderWizardDevices();
  } else if (wizardScan === "cancelled") {
    title.textContent = "Búsqueda cancelada";
    $("scanSub").textContent = "Podés buscar de nuevo o ingresar la dirección a mano.";
    $("scanDevices").textContent = "";
  } else {
    title.textContent = "No encontré ningún Buddy";
    $("scanSub").textContent = "Puede que el router tenga la red aislada.";
    $("scanDevices").textContent = "";
  }
  $("manualHelp").hidden = $("manualForm").hidden || found;
}

async function startDiscovery() {
  const seq = ++wizardScanSeq;
  wizardScan = "searching";
  wizardFound = [];
  wizardSelected = 0;
  $("wizErr").hidden = true;
  renderWizardScan();
  if (!invoke) {
    // Cáscara sin Tauri: no hay red que consultar, va directo al manual.
    wizardScan = "none";
    renderWizardScan();
    $("scanSub").textContent =
      "Sin la app no puedo buscar en tu red; ingresá la dirección a mano.";
    $("manualHelp").hidden = false;
    setManualOpen(true);
    return;
  }
  try {
    const found = await invoke("discover_buddies", { timeoutMs: 2200 });
    if (seq !== wizardScanSeq || !wizardOpen) return;
    wizardFound = Array.isArray(found) ? found : [];
    wizardScan = wizardFound.length ? "found" : "none";
    renderWizardScan();
    if (!wizardFound.length) {
      // Sin resultados, el camino manual queda a la vista (estado 03).
      setManualOpen(true);
      $("wizAddr").focus();
    }
  } catch (error) {
    if (seq !== wizardScanSeq || !wizardOpen) return;
    wizardFound = [];
    wizardScan = "none";
    renderWizardScan();
    $("scanSub").textContent =
      "No pude consultar la red; ingresá la dirección a mano.";
    setManualOpen(true);
  }
}

function cancelDiscovery() {
  wizardScanSeq++;
  wizardScan = "cancelled";
  renderWizardScan();
  $("manualHelp").hidden = false;
  setManualOpen(true);
  $("wizAddr").focus();
}

async function saveConnection(address, button) {
  const go = button ?? $("wizGo");
  const label = go.textContent;
  go.disabled = true;
  go.textContent = "Probando…";
  $("wizErr").hidden = true;
  try {
    connection = await invoke("connection_save", { address });
    closeWizard();
    await refresh();
  } catch (error) {
    // El error vive en el fallback manual (estado 03): se abre para que se lea.
    setManualOpen(true);
    wizError(error?.message ?? "No pude conectarme con el equipo");
  } finally {
    go.disabled = false;
    go.textContent = label;
  }
}

async function submitWizard(event) {
  event.preventDefault();
  const host = $("wizAddr").value.trim();
  const port = $("wizPort").value.trim();
  if (!host) {
    setManualOpen(true);
    wizError("Falta la dirección del equipo");
    return;
  }
  await saveConnection(port ? host + ":" + port : host, $("wizGo"));
}

async function connectSelectedBuddy() {
  const buddy = wizardFound[wizardSelected];
  if (!buddy) return;
  await saveConnection(buddy.host + ":" + buddy.port, $("scanConnect"));
}

// ── pantalla del LCD (S9) ───────────────────────────────────────────────────

function screenName(index) {
  const names = status?.names ?? [];
  if (names[index]) return names[index];
  return FALLBACK_SCREENS[index]?.name ?? `#${index}`;
}

function renderScreens() {
  const host = $("screens");
  host.textContent = "";
  const online = Boolean(status);
  // El orden y los nombres los manda el equipo: puede haber renombrado
  // "Sofía" a "BICHO" desde el panel y el popover no tiene por qué saberlo.
  const order = status?.order?.length ? status.order : FALLBACK_SCREENS.map((_, i) => i);

  order.forEach((index) => {
    const fallback = FALLBACK_SCREENS[index] ?? FALLBACK_SCREENS[0];
    const button = document.createElement("button");
    button.className = "tile";
    button.type = "button";
    button.dataset.index = String(index);
    button.setAttribute("aria-pressed", status?.screen === index ? "true" : "false");
    button.disabled = !online;
    button.innerHTML =
      '<svg viewBox="0 0 24 24" aria-hidden="true">' +
      fallback.icon +
      "</svg>" +
      '<span class="label"></span>' +
      '<span class="flag">En pantalla</span>';
    button.querySelector(".label").textContent = screenName(index);
    button.addEventListener("click", () => chooseScreen(index));
    host.appendChild(button);
  });

  $("screenNow").textContent = status ? `${status.screen + 1}/${order.length}` : "—";
}

async function chooseScreen(index) {
  if (status?.screen === index) return;
  try {
    await invoke("device_screen", { index });
    // El equipo confirma con 200 pero el estado real se lee, no se supone.
    await refresh();
  } catch (error) {
    setOnline(false, "Error", error?.message);
  }
}

// ── temporizador (S4) ───────────────────────────────────────────────────────

function clock(ms) {
  const total = Math.max(0, Math.round(ms / 1000));
  const minutes = Math.floor(total / 60);
  const seconds = total % 60;
  return `${String(minutes).padStart(2, "0")}:${String(seconds).padStart(2, "0")}`;
}

function renderFocus() {
  const focus = status?.focus;
  const active = Boolean(focus?.active);
  const finished = Boolean(focus?.finished);

  $("focusLabel").textContent = finished
    ? "Terminado"
    : active
      ? "Concentración"
      : "Pomodoro";

  // El número sale de `remainingMs` del equipo: el popover no lleva su propio
  // contador, sólo pinta lo último que le dijeron.
  const shown = active || finished ? (focus?.remainingMs ?? 0) : selectedMinutes * 60_000;
  $("focusClock").textContent = clock(shown);
  const totalMinutes = active || finished ? Math.max(1, Math.round((focus?.seconds ?? 0) / 60)) : selectedMinutes;
  $("focusTotal").textContent = ` /${totalMinutes}`;

  $("focusMeta").textContent = active
    ? `${totalMinutes} min · vuelve a Sofía al terminar`
    : status
      ? "Listo"
      : "—";

  document.querySelectorAll(".chip[data-min]").forEach((chip) => {
    const value = chip.dataset.min;
    const pressed = value === "custom" ? false : Number(value) === selectedMinutes;
    chip.setAttribute("aria-pressed", pressed ? "true" : "false");
    chip.disabled = !status;
  });

  const stop = $("btnFocusStop");
  stop.disabled = !status;
  stop.textContent = active ? "Parar" : "Arrancar";
  $("btnFocusPlus").disabled = !status || !active;
}

async function setFocus(seconds) {
  try {
    await invoke("device_focus", { seconds });
    await refresh();
  } catch (error) {
    setOnline(false, "Error", error?.message);
  }
}

function wireFocus() {
  document.querySelectorAll(".chip[data-min]").forEach((chip) => {
    chip.addEventListener("click", () => {
      const value = chip.dataset.min;
      if (value === "custom") {
        $("focusCustom").hidden = !$("focusCustom").hidden;
        if (!$("focusCustom").hidden) $("focusMinutes").focus();
        return;
      }
      selectedMinutes = Number(value);
      $("focusCustom").hidden = true;
      renderFocus();
      setFocus(selectedMinutes * 60);
    });
  });

  $("btnFocusCustom").addEventListener("click", () => {
    const minutes = Number($("focusMinutes").value);
    if (!Number.isFinite(minutes) || minutes < 1) {
      $("focusMinutes").focus();
      return;
    }
    selectedMinutes = Math.min(240, Math.round(minutes));
    $("focusCustom").hidden = true;
    renderFocus();
    setFocus(selectedMinutes * 60);
  });

  $("btnFocusStop").addEventListener("click", () => {
    // Arrancar sin sesión usa el chip elegido; parar manda 0, que cancela.
    if (status?.focus?.active) setFocus(0);
    else setFocus(selectedMinutes * 60);
  });

  $("btnFocusPlus").addEventListener("click", () => {
    // "+5 MIN suma sobre el restante informado" (S4), no sobre el total.
    const remaining = Math.round((status?.focus?.remainingMs ?? 0) / 1000);
    setFocus(remaining + 300);
  });
}

// ── brillo del LCD y LED (S3) ────────────────────────────────────────────────
//
// Los dos endpoints son públicos en el equipo y angostos: brillo por un lado,
// color/nivel/efecto por el otro. La app no guarda nada de esto como preferencia
// propia: el estado real está en el equipo y `GET /api/status` lo publica, así que
// el popover muestra lo que el equipo dice y no un recuerdo de la última vez.
const light = { brightness: 50, r: 255, g: 255, b: 255, level: 128, effect: 0 };
/** Escrituras en vuelo: mientras haya una, el sondeo no adopta el estado del
 *  equipo, porque el que va a llegar es el de antes del cambio. */
let lightPending = 0;

function hexFromRgb(r, g, b) {
  return `#${[r, g, b].map((value) => (value & 0xff).toString(16).padStart(2, "0")).join("")}`;
}

function rgbFromHex(hex) {
  const match = /^#?([0-9a-f]{6})$/i.exec(hex ?? "");
  if (!match) return null;
  const value = Number.parseInt(match[1], 16);
  return { r: (value >> 16) & 0xff, g: (value >> 8) & 0xff, b: value & 0xff };
}

/** `level` es 0..255 en el alambre, pero el dueño lee un porcentaje: es el mismo
 *  número que muestra la pantalla CONFIG del equipo. */
function ledPercent(level) {
  return Math.round((level / 255) * 100);
}

/**
 * Adopta el estado del equipo. Se llama sólo desde el sondeo, y sólo cuando no
 * hay una escritura en vuelo.
 *
 * Un control que el dueño está agarrando no se pisa: el sondeo cada cinco
 * segundos movería el pulgar de abajo del dedo, y con el modo "soltar para
 * aplicar" eso mandaría un valor que nadie eligió.
 *
 * Va separado de `renderLight` a propósito: pintar nunca puede cambiar el valor
 * que el dueño acaba de elegir. Cuando las dos cosas vivían en la misma función,
 * tocar un chip de efecto lo mandaba y enseguida `renderLight` lo pisaba con el
 * valor viejo del último sondeo, así que el equipo recibía el efecto anterior.
 */
function adoptLight() {
  if (!status || lightPending > 0) return;
  if (document.activeElement !== $("lcdRange")) {
    light.brightness = status.display?.brightness ?? light.brightness;
  }
  if (document.activeElement !== $("ledRange")) {
    light.level = status.rgb?.level ?? light.level;
  }
  if (document.activeElement !== $("ledColor")) {
    light.r = status.rgb?.r ?? light.r;
    light.g = status.rgb?.g ?? light.g;
    light.b = status.rgb?.b ?? light.b;
  }
  light.effect = status.rgb?.effect ?? light.effect;
}

/** Pinta los controles con el estado que ya está en `light`. No lo modifica. */
function renderLight() {
  const online = Boolean(status);

  $("lcdRange").disabled = !online;
  $("ledRange").disabled = !online;
  $("ledColor").disabled = !online;
  document.querySelectorAll("[data-effect]").forEach((chip) => {
    chip.disabled = !online;
    chip.setAttribute(
      "aria-pressed",
      Number(chip.dataset.effect) === light.effect ? "true" : "false",
    );
  });

  $("lcdRange").value = String(light.brightness);
  $("lcdValue").textContent = online ? `${light.brightness}%` : "—";
  $("ledRange").value = String(light.level);
  $("ledValue").textContent = online ? `${ledPercent(light.level)}%` : "—";
  if (online) $("ledColor").value = hexFromRgb(light.r, light.g, light.b);
  $("lightMeta").textContent = !online
    ? "sin conexión"
    : status.rgb?.asleep
      ? "LED dormido"
      : "sin sesión";
}

async function sendLcd() {
  if (!status) return;
  lightPending += 1;
  try {
    await invoke("device_lcd", { brightness: light.brightness });
  } catch (error) {
    setOnline(false, "Error", error?.message);
  } finally {
    lightPending -= 1;
    renderLight();
  }
}

async function sendLed() {
  if (!status) return;
  lightPending += 1;
  try {
    await invoke("device_led", {
      red: light.r,
      green: light.g,
      blue: light.b,
      level: light.level,
      effect: light.effect,
    });
  } catch (error) {
    setOnline(false, "Error", error?.message);
  } finally {
    lightPending -= 1;
    renderLight();
  }
}

/**
 * Se manda al soltar, no al arrastrar: cada pedido es un POST al equipo por la
 * LAN, y un dedo que se mueve son decenas de pedidos que el equipo no puede
 * distinguir de un dueño indeciso. El número se actualiza en vivo igual.
 */
function wireLight() {
  const lcd = $("lcdRange");
  lcd.addEventListener("input", () => {
    light.brightness = Number(lcd.value);
    $("lcdValue").textContent = `${light.brightness}%`;
  });
  lcd.addEventListener("change", () => sendLcd());

  const led = $("ledRange");
  led.addEventListener("input", () => {
    light.level = Number(led.value);
    $("ledValue").textContent = `${ledPercent(light.level)}%`;
  });
  led.addEventListener("change", () => sendLed());

  $("ledColor").addEventListener("change", (event) => {
    const rgb = rgbFromHex(event.target.value);
    if (!rgb) return;
    Object.assign(light, rgb);
    sendLed();
  });

  document.querySelectorAll("[data-effect]").forEach((chip) => {
    chip.addEventListener("click", () => {
      light.effect = Number(chip.dataset.effect);
      renderLight();
      sendLed();
    });
  });
}

// ── calendario (S6) ─────────────────────────────────────────────────────────

function minutesLabel(minutes) {
  if (minutes <= 0) return "ahora";
  if (minutes < 60) return `en ${minutes} min`;
  const hours = Math.floor(minutes / 60);
  const rest = minutes % 60;
  return rest ? `en ${hours} h ${rest} min` : `en ${hours} h`;
}

function renderCalendar(data, events) {
  lastCalendar = data;
  $("calLogin").hidden = true;
  $("calNextWhat").textContent = data?.hasNext ? data.nextSummary || "Sin título" : "Sin citas próximas";
  $("calNextWhere").textContent = data?.hasNext
    ? `${data.selectedName || "el calendario elegido"} · ${minutesLabel(data.nextInMin ?? 0)}`
    : data?.authorized
      ? "Google Calendar no tiene nada a la vista"
      : "Google Calendar no está autorizado en el equipo";
  // La columna grande es una HORA, no un recordatorio: mostrar el aviso (10′)
  // al lado de "en 12 min" repetía la misma información con otro número.
  // La ventana del equipo ahora arranca en la medianoche local, así que el
  // primer evento de la lista puede ser uno que ya pasó: la hora se toma del
  // mismo evento que el equipo llama "próxima cita", y si no se puede casar
  // (relojes desfasados) se cae al aviso en minutos en vez de mentir.
  const list = events?.events ?? [];
  const tz = events?.tz ?? 0;
  const day = deviceDay(events);
  const nowSec = Math.floor(Date.now() / 1000);
  const next = nextEvent(list, nowSec);
  const labelled =
    Boolean(next) &&
    data?.hasNext &&
    (next.summary || "Sin título") === (data.nextSummary || "Sin título");
  $("calNextHour").textContent = data?.hasNext
    ? labelled
      ? next.allDay
        ? isToday(next, day)
          ? "hoy"
          : dayLabel(next.startEpoch, day, tz)
        : eventClock(next.startEpoch, tz)
      : `${data.nextLeadMin ?? 0}′`
    : "--:--";
  $("calNextDay").textContent = data?.hasNext ? "Próxima cita" : "Calendario";
  // El contador es de hoy, no de la ventana de 26 h: el dueño pidió el día.
  $("calMeta").textContent = calendarMeta(data, events);

  // La lista del día viaja en otro endpoint (`GET /api/calendar/events`), que
  // se pide después; acá se deja el espacio para no taparlo con un renglón
  // provisorio.
  $("calAgenda").textContent = "";
}

/**
 * El contador de la cabecera del calendario.
 *
 * "sin sesión" sólo vale cuando falta la del panel. Un equipo configurado pero
 * sin cuenta de Google no tiene sesión que pedir: ahí el problema es la
 * autorización y la cabecera lo dice con otra palabra.
 */
function calendarMeta(data, events) {
  if (!data || typeof data.kind !== "string") return "sin datos";
  if (!data.configured) return "sin configurar";
  if (!data.authorized) return "sin Google";
  if (!events) return `${data.eventCount ?? 0} eventos`;
  const day = deviceDay(events);
  const today = (events.events ?? []).filter((event) => isToday(event, day)).length;
  return today ? `${today} hoy` : "sin eventos hoy";
}

/**
 * La medianoche local de un epoch, con el offset fijo del equipo.
 *
 * Es la misma aritmética que `calendarLocalMidnight` del firmware: el día que
 * vale es el del dueño, no el de la PC que corre el popover.
 */
function localMidnight(epoch, tz) {
  const offset = tz * 3600;
  const local = epoch + offset;
  const intoDay = ((local % 86400) + 86400) % 86400;
  return local - intoDay - offset;
}

/**
 * Los bordes del día que manda el equipo (`dayStart`/`dayEnd`).
 *
 * Un firmware viejo no los publica y llegan en 0: ahí se derivan del `tz`, para
 * que actualizar la app sola no deje la agenda sin secciones.
 */
function deviceDay(data) {
  const tz = data?.tz ?? 0;
  if (data?.dayStart > 0 && data?.dayEnd > data.dayStart) {
    return { start: data.dayStart, end: data.dayEnd };
  }
  const start = localMidnight(Math.floor(Date.now() / 1000), tz);
  return { start, end: start + 86400 };
}

/** Si el evento toca el día local: lo que empieza hoy y lo que ya está corriendo. */
function isToday(event, day) {
  const start = event.startEpoch ?? 0;
  const end = event.endEpoch ?? start;
  return start < day.end && end > day.start;
}

/** El próximo evento, con la misma regla que `calendarStatusInfo`: lo que
 *  empezó hace más de una hora ya no es "próximo", y la lista viene ordenada. */
function nextEvent(list, nowSec) {
  return list.find((event) => (event.startEpoch ?? 0) >= nowSec - 3600) ?? null;
}

/**
 * Hora local del evento a partir del epoch UTC y del offset del equipo.
 *
 * `tz` son horas (puede ser 5.5): se suma el offset en segundos y se leen los
 * componentes en UTC, así el resultado no depende de la zona horaria del PC —
 * el equipo es el que sabe dónde está el dueño.
 */
function eventClock(epoch, tz) {
  const shifted = new Date((epoch + tz * 3600) * 1000);
  const hours = String(shifted.getUTCHours()).padStart(2, "0");
  const minutes = String(shifted.getUTCMinutes()).padStart(2, "0");
  return `${hours}:${minutes}`;
}

/** El renglón de una agenda sin filas, con las palabras de S6. */
function agendaEmptyText(failure) {
  if (failure) return failure;
  if (lastCalendar && lastCalendar.authorized === false) {
    return lastCalendar.lastError || "El equipo no está conectado a Google.";
  }
  return "Sin eventos para hoy.";
}

function agendaRow(hourText, allDay, summary, location, past) {
  const row = document.createElement("div");
  row.className = past ? "agenda-row is-past" : "agenda-row";

  const hour = document.createElement("span");
  hour.className = allDay ? "hour is-allday" : "hour";
  hour.textContent = hourText;

  const text = document.createElement("span");
  const what = document.createElement("span");
  what.className = "what";
  what.textContent = summary || "Sin título";
  text.appendChild(what);
  if (location) {
    const where = document.createElement("span");
    where.className = "where";
    where.textContent = location;
    text.appendChild(where);
  }

  row.append(hour, text);
  return row;
}

/** El rótulo de un día dentro de la agenda, con la regla que lo separa. */
function agendaDayTag(title) {
  const tag = document.createElement("div");
  tag.className = "daytag";
  const label = document.createElement("span");
  label.textContent = title;
  const rule = document.createElement("span");
  rule.className = "rule";
  tag.append(label, rule);
  return tag;
}

const WEEKDAYS = [
  "domingo",
  "lunes",
  "martes",
  "miércoles",
  "jueves",
  "viernes",
  "sábado",
];

/** El número de día local de un epoch: días desde 1970 en el offset del equipo. */
function localDayIndex(epoch, tz) {
  return Math.floor((epoch + tz * 3600) / 86400);
}

/**
 * El día de la semana de un número de día local.
 *
 * 1970-01-01 (día 0) fue jueves, así que el índice 0 es el cuarto día de la
 * semana si el domingo es 0. Se evita `Date` a propósito: el equipo ya dijo qué
 * día es, no hay zona horaria que resolver acá.
 */
function weekdayName(index) {
  return WEEKDAYS[(((index + 4) % 7) + 7) % 7];
}

/**
 * El rótulo del día de un evento: "hoy", "mañana" o su día de la semana.
 *
 * Lo usan la lista y la tarjeta de "próxima cita": son el mismo dato, no pueden
 * decir cosas distintas. En minúsculas porque el rótulo de la lista se pasa a
 * mayúsculas por CSS y la hora de la tarjeta no.
 */
function dayLabel(epoch, day, tz) {
  const index = localDayIndex(epoch, tz);
  const todayIndex = localDayIndex(day.start, tz);
  if (index === todayIndex) return "hoy";
  if (index === todayIndex + 1) return "mañana";
  return weekdayName(index);
}

/**
 * La agenda agrupada por día local, en el orden del equipo.
 *
 * El primero se rotula **Hoy** y el siguiente **Mañana**, pero la ventana del
 * equipo llega 26 h adelante: a las 23:50 entra el día siguiente al de mañana, y
 * llamarlo "Mañana" sería mentir. Ese caso (y cualquier otro) se rotula con su
 * día de la semana. Un evento que arrancó ayer y sigue abierto es de hoy; uno que
 * ya terminó antes de la medianoche local no es de nadie y se descarta.
 */
function agendaGroups(events, day, tz) {
  const todayIndex = localDayIndex(day.start, tz);
  const groups = new Map();
  events.forEach((event) => {
    const start = event.startEpoch ?? 0;
    const inToday = isToday(event, day);
    if (!inToday && (event.endEpoch ?? start) <= day.start) return;
    const index = inToday ? todayIndex : localDayIndex(start, tz);
    if (!groups.has(index)) groups.set(index, []);
    groups.get(index).push(event);
  });
  return Array.from(groups.entries())
    .sort((a, b) => a[0] - b[0])
    .map(([index, rows]) => ({
      label: index === todayIndex ? "hoy" : index === todayIndex + 1 ? "mañana" : weekdayName(index),
      rows,
    }));
}

/** El renglón sin filas, con las palabras de S6. */
function agendaEmpty(match) {
  const row = document.createElement("div");
  row.className = "agenda-empty";
  row.textContent = match;
  return row;
}

/**
 * Agenda del día (S4). El orden es el que manda el equipo: no se reordena.
 *
 * Dos secciones reales, no una lista mezclada: HOY con todos los eventos de hoy
 * (los que ya terminaron, atenuados; un evento de todo el día, rotulado "todo el
 * día") y MAÑANA con el resto de la ventana que el equipo consultó. Un evento de
 * otro día nunca aparece dentro de "Hoy".
 */
function renderAgenda(data, failure) {
  const agenda = $("calAgenda");
  agenda.textContent = "";
  if (failure) {
    agenda.appendChild(agendaEmpty(agendaEmptyText(failure)));
    return;
  }
  if (lastCalendar && lastCalendar.authorized === false) {
    // Sin autorización no hay días que separar: se dice el motivo y nada más.
    agenda.appendChild(agendaEmpty(agendaEmptyText(null)));
    return;
  }

  const tz = data?.tz ?? 0;
  const events = data?.events ?? [];
  const day = deviceDay(data);
  const nowSec = Math.floor(Date.now() / 1000);
  const groups = agendaGroups(events, day, tz);

  const row = (event) => {
    const hour = event.allDay ? "todo el día" : eventClock(event.startEpoch ?? 0, tz);
    const end = event.endEpoch ?? event.startEpoch ?? 0;
    return agendaRow(hour, Boolean(event.allDay), event.summary, event.location, end <= nowSec);
  };

  const today = groups.find((group) => group.label === "hoy");
  agenda.appendChild(agendaDayTag("hoy"));
  if (today) {
    today.rows.forEach((event) => agenda.appendChild(row(event)));
  } else {
    agenda.appendChild(agendaEmpty("Sin eventos para hoy."));
  }
  groups
    .filter((group) => group.label !== "hoy")
    .forEach((group) => {
      agenda.appendChild(agendaDayTag(group.label));
      group.rows.forEach((event) => agenda.appendChild(row(event)));
    });
}

function showCalendarSession(message) {
  const form = $("calLogin");
  form.hidden = false;
  $("calErr").hidden = !message;
  if (message) $("calErr").textContent = message;
  $("calNextWhat").textContent = "Pide sesión del panel";
  $("calNextWhere").textContent = "El calendario es privado, incluso para leer";
  $("calNextHour").textContent = "--:--";
  $("calNextDay").textContent = "Calendario";
  $("calMeta").textContent = "privado";
  // La agenda no se inventa: sin sesión no hay lista, y el renglón usa las
  // mismas palabras que la tarjeta.
  const agenda = $("calAgenda");
  agenda.textContent = "";
  const row = document.createElement("div");
  row.className = "agenda-empty";
  row.textContent = "El equipo pide sesión del panel";
  agenda.appendChild(row);
}

async function loadCalendar() {
  if (!status) return;
  let next = null;
  let events = null;
  let failure = null;

  try {
    next = await invoke("panel_calendar");
  } catch (error) {
    failure = error;
  }
  if (!failure) {
    try {
      events = await invoke("panel_calendar_events");
    } catch (error) {
      failure = error;
    }
  }

  if (failure?.code === 401) {
    calendarAsksSession = true;
    lastCalendar = null;
    showCalendarSession(null);
    return;
  }

  calendarAsksSession = false;
  // Un endpoint que falla no borra al otro: la próxima cita y la agenda son dos
  // pedidos distintos, y con un firmware viejo (sin `/api/calendar/events`) el
  // dueño igual tiene que ver su próxima cita con la tarjeta entera.
  if (events) lastEvents = events;
  if (next) {
    renderCalendar(next, events);
  } else {
    renderCalendar({ lastError: failure?.message }, null);
  }
  renderAgenda(events, events ? null : agendaFailureText(failure));
}

/** El motivo por el que no hay agenda, con las palabras del dueño. */
function agendaFailureText(failure) {
  // 404 del equipo = firmware sin el endpoint: no hay nada que reintentar, hay
  // que actualizarlo. Sin esto el popover muestra el texto crudo del firmware.
  if (failure?.code === 404) {
    return "Actualizá el firmware del equipo para ver la agenda del día.";
  }
  return failure?.message ?? "No pude pedir la agenda del día";
}

function wireCalendar() {
  $("btnCalAgenda").addEventListener("click", () => setPopoverExpanded(!popoverExpanded));
  $("btnCalMonth").addEventListener("click", () => toggleMonthView());
  $("calPrev").addEventListener("click", () => stepMonth(-1));
  $("calNextMonth").addEventListener("click", () => stepMonth(1));
  $("calToday").addEventListener("click", () => goToTodayMonth());

  $("calLogin").addEventListener("submit", async (event) => {
    event.preventDefault();
    const user = $("calUser").value.trim();
    const pass = $("calPass").value;
    if (!user || !pass) {
      $("calErr").hidden = false;
      $("calErr").textContent = "Usuario y clave del panel";
      return;
    }
    try {
      const opened = await invoke("panel_login", { user, pass });
      // La contraseña no se guarda en ningún lado: se manda y se olvida.
      $("calPass").value = "";
      if (!opened) {
        showCalendarSession("El equipo no abrió la sesión");
        return;
      }
      await loadCalendar();
    } catch (error) {
      showCalendarSession(error?.message ?? "No pude iniciar sesión");
    }
  });
}

// ── la grilla del mes (S1) ───────────────────────────────────────────────────
//
// La ventana de la grilla la decide el equipo: `gridStart`/`gridEnd` llegan como
// medianoches locales suyas, así que acá no hay un solo cálculo de zona horaria.
// Todo se mide en "índice de día local": días desde 1970 en el offset del dueño,
// que es la misma cuenta que ya usa la agenda del día.
const MONTH_NAMES = [
  "enero",
  "febrero",
  "marzo",
  "abril",
  "mayo",
  "junio",
  "julio",
  "agosto",
  "septiembre",
  "octubre",
  "noviembre",
  "diciembre",
];

let monthView = {
  open: false,
  year: 0,
  month: 0,
  data: null,
  error: null,
  loading: false,
  selected: 0,
};

/** El índice de día local de una fecha civil, sin dejar que `Date` aplique la
 *  zona del PC: se arma en UTC a propósito. */
function dayIndexFromCivil(year, month, day) {
  return Date.UTC(year, month - 1, day) / 86400000;
}

/** La fecha civil de un índice de día local. */
function civilFromDayIndex(index) {
  const date = new Date(index * 86400000);
  return {
    year: date.getUTCFullYear(),
    month: date.getUTCMonth() + 1,
    day: date.getUTCDate(),
  };
}

/** Los bordes de un día local en epoch UTC. */
function dayBounds(index, tz) {
  const start = index * 86400 - tz * 3600;
  return { start, end: start + 86400 };
}

/** Si el evento toca ese día: la misma regla que `isToday`, para cualquier día
 *  de la grilla. Un evento que cruza la medianoche aparece en los dos. */
function eventOnDay(event, index, tz) {
  const day = dayBounds(index, tz);
  const start = event.startEpoch ?? 0;
  const end = event.endEpoch ?? start;
  return start < day.end && end > day.start;
}

function monthEventsOn(index, data) {
  const tz = data?.tz ?? 0;
  return (data?.events ?? []).filter((event) => eventOnDay(event, index, tz));
}

/** El mes que el dueño está mirando, o el de hoy si todavía no eligió ninguno.
 *  "Hoy" sale del equipo cuando ya contestó una vez; el reloj del PC es el
 *  último recurso y la respuesta lo corrige sola. */
function currentMonth() {
  if (monthView.year && monthView.month) {
    return { year: monthView.year, month: monthView.month };
  }
  const tz = monthView.data?.tz ?? lastEvents?.tz ?? 0;
  const anchor = lastEvents?.dayStart > 0
    ? lastEvents.dayStart
    : Math.floor(Date.now() / 1000);
  const civil = civilFromDayIndex(localDayIndex(anchor, tz));
  return { year: civil.year, month: civil.month };
}

function paintMonthTitle() {
  const { year, month } = currentMonth();
  const label = `${MONTH_NAMES[month - 1] ?? ""} ${year}`;
  $("calMonthTitle").textContent = monthView.loading ? `${label}…` : label;
  $("calToday").title = "Volver a hoy";
}

function paintMonthNote() {
  const note = $("calMonthNote");
  if (monthView.error) {
    note.hidden = false;
    note.textContent = monthView.error;
    return;
  }
  if (monthView.loading) {
    note.hidden = false;
    note.textContent = "Pidiendo el mes al equipo…";
    return;
  }
  if (monthView.data?.truncated) {
    note.hidden = false;
    note.textContent = "El equipo llegó a su tope de eventos: el mes está cortado.";
    return;
  }
  note.hidden = true;
  note.textContent = "";
}

/** La grilla entera: todas las semanas que el equipo mandó, incluidos los días
 *  del mes vecino, que se dibujan atenuados en vez de dejar un hueco. */
function renderMonthGrid() {
  const grid = $("calGrid");
  grid.textContent = "";
  const data = monthView.data;
  if (!data) return;

  const tz = data.tz ?? 0;
  const first = localDayIndex(data.gridStart, tz);
  const last = localDayIndex(data.gridEnd, tz);
  const monthFirst = localDayIndex(data.monthStart, tz);
  const monthLast = localDayIndex(data.monthEnd, tz);
  const todayIndex = localDayIndex(Math.floor(Date.now() / 1000), tz);

  for (let index = first; index < last; index++) {
    const civil = civilFromDayIndex(index);
    const cell = document.createElement("button");
    cell.type = "button";
    cell.className = "cal-cell";
    cell.setAttribute("role", "gridcell");
    cell.setAttribute(
      "aria-label",
      `${civil.day} de ${MONTH_NAMES[civil.month - 1]}`,
    );
    cell.setAttribute("aria-selected", index === monthView.selected ? "true" : "false");
    if (index < monthFirst || index >= monthLast) cell.classList.add("is-out");
    // Lunes es 0: el sábado y el domingo son los dos últimos de la fila.
    const weekday = (((index + 3) % 7) + 7) % 7;
    if (weekday >= 5) cell.classList.add("is-weekend");
    if (index === todayIndex) cell.classList.add("is-today");

    const number = document.createElement("span");
    number.className = "num";
    number.textContent = String(civil.day);
    cell.appendChild(number);

    const rows = monthEventsOn(index, data);
    if (rows.length) {
      const pips = document.createElement("span");
      pips.className = "cal-pips";
      // Tres marcas y un punto más: el número real se lee abajo, en el día
      // elegido, que es lo único legible en una celda de 48 px.
      rows.slice(0, 3).forEach((event) => {
        const pip = document.createElement("i");
        pip.className = event.allDay ? "cal-pip is-allday" : "cal-pip";
        pips.appendChild(pip);
      });
      if (rows.length > 3) {
        const more = document.createElement("i");
        more.className = "cal-pip is-more";
        pips.appendChild(more);
      }
      cell.appendChild(pips);
    }

    cell.addEventListener("click", () => selectMonthDay(index));
    grid.appendChild(cell);
  }
}

/** El día elegido, con sus eventos: es donde la grilla se vuelve legible. */
function renderMonthDayList() {
  const list = $("calDayList");
  list.textContent = "";
  const data = monthView.data;
  if (!data) return;

  const tz = data.tz ?? 0;
  const todayIndex = localDayIndex(Math.floor(Date.now() / 1000), tz);
  const civil = civilFromDayIndex(monthView.selected);
  const title =
    monthView.selected === todayIndex
      ? "hoy"
      : `${weekdayName(monthView.selected)}, ${civil.day} de ${MONTH_NAMES[civil.month - 1]}`;
  list.appendChild(agendaDayTag(title));

  const rows = monthEventsOn(monthView.selected, data);
  if (!rows.length) {
    list.appendChild(agendaEmpty("Sin eventos este día."));
    return;
  }
  rows.forEach((event) => list.appendChild(monthRow(event, tz)));
}

/** Una fila del día elegido. Se toca para editarla: el editor abre con ese
 *  evento, su `id` y su `etag`, que es lo que el equipo necesita para cambiarlo
 *  sin pisar un cambio hecho en otro lado. */
function monthRow(event, tz) {
  const row = document.createElement("button");
  row.type = "button";
  row.className = "cal-row";
  const hour = document.createElement("span");
  hour.className = event.allDay ? "hour is-allday" : "hour";
  hour.textContent = event.allDay
    ? "todo el día"
    : eventClock(event.startEpoch ?? 0, tz);
  const text = document.createElement("span");
  const what = document.createElement("span");
  what.className = "what";
  what.textContent = event.summary || "Sin título";
  text.appendChild(what);
  if (event.location) {
    const where = document.createElement("span");
    where.className = "where";
    where.textContent = event.location;
    text.appendChild(where);
  }
  row.append(hour, text);
  row.addEventListener("click", () => openEditor(event));
  return row;
}

function renderMonth() {
  paintMonthTitle();
  paintMonthNote();
  renderMonthGrid();
  renderMonthDayList();
}

/** El día que conviene dejar elegido al cambiar de mes: hoy si está a la vista,
 *  y si no el primero del mes que se está mirando. */
function selectedDayFor(data) {
  const tz = data?.tz ?? 0;
  const todayIndex = localDayIndex(Math.floor(Date.now() / 1000), tz);
  const first = localDayIndex(data.monthStart, tz);
  const last = localDayIndex(data.monthEnd, tz);
  if (todayIndex >= first && todayIndex < last) return todayIndex;
  return first;
}

async function loadMonth(year, month) {
  if (!status) return;
  monthView.loading = true;
  monthView.error = null;
  monthView.year = year;
  monthView.month = month;
  renderMonth();
  try {
    const data = await invoke("panel_calendar_month", { year, month });
    monthView.data = data;
    monthView.year = data?.year || year;
    monthView.month = data?.month || month;
    monthView.selected = selectedDayFor(data);
    calendarAsksSession = false;
    $("calLogin").hidden = true;
  } catch (error) {
    monthView.data = null;
    if (error?.code === 401) {
      // El mes es tan privado como el día: el 401 del panel se atiende con el
      // mismo formulario, no con otro mensaje.
      calendarAsksSession = true;
      monthView.error = null;
      monthView.loading = false;
      showCalendarSession(null);
      renderMonth();
      return;
    }
    monthView.error = error?.message ?? "No pude pedir el mes";
  } finally {
    monthView.loading = false;
    renderMonth();
  }
}

function selectMonthDay(index) {
  monthView.selected = index;
  renderMonthGrid();
  renderMonthDayList();
}

function stepMonth(delta) {
  const { year, month } = currentMonth();
  const next = new Date(Date.UTC(year, month - 1 + delta, 1));
  loadMonth(next.getUTCFullYear(), next.getUTCMonth() + 1);
}

function goToTodayMonth() {
  const { year, month } = currentMonth();
  const tz = monthView.data?.tz ?? lastEvents?.tz ?? 0;
  const todayIndex = localDayIndex(Math.floor(Date.now() / 1000), tz);
  monthView.selected = todayIndex;
  if (year === monthView.year && month === monthView.month && monthView.data) {
    renderMonthGrid();
    renderMonthDayList();
    return;
  }
  loadMonth(year, month);
}

/** La tarjeta del calendario tiene tres vistas y una sola tarjeta: el día, el
 *  mes y el editor. Nunca dos a la vez, y el pie queda siempre visible. */
let calendarView = "day"; // "day" | "month" | "editor"

function setCalendarView(view) {
  calendarView = view;
  $("calDay").hidden = view !== "day";
  $("calMonth").hidden = view !== "month";
  $("calEditor").hidden = view !== "editor";
  const button = $("btnCalMonth");
  const monthMode = view !== "day";
  button.setAttribute("aria-pressed", monthMode ? "true" : "false");
  button.textContent = monthMode ? "Ver el día" : "Ver el mes";
}

/** Abre o cierra la vista de mes sin tocar la tarjeta del día. */
async function toggleMonthView() {
  if (calendarView !== "day") {
    setCalendarView("day");
    return;
  }
  monthView.open = true;
  setCalendarView("month");
  if (monthView.data && monthView.year && monthView.month) {
    renderMonth();
    return;
  }
  if (!status) {
    monthView.error = "Sin conexión con el equipo";
    renderMonth();
    return;
  }
  const { year, month } = currentMonth();
  await loadMonth(year, month);
}

// ── el editor de eventos (S2b) ──────────────────────────────────────────────
//
// Las horas se escriben en la hora del EQUIPO: el popover no tiene zona horaria
// propia, el dueño sí. `datetime-local` da el texto, y la conversión a epoch usa
// el `tz` que manda el firmware, así que un evento de las 15:00 es de las 15:00
// en el calendario y no en la PC que abrió el popover.
let editor = { id: "", etag: "", allDay: false, deleteArmed: false };

function pad2(value) {
  return String(value).padStart(2, "0");
}

/** El texto de un `datetime-local` para un epoch, en la hora del equipo. */
function epochToLocalInput(epoch, tz) {
  const shifted = new Date((epoch + tz * 3600) * 1000);
  return (
    `${shifted.getUTCFullYear()}-${pad2(shifted.getUTCMonth() + 1)}-${pad2(shifted.getUTCDate())}` +
    `T${pad2(shifted.getUTCHours())}:${pad2(shifted.getUTCMinutes())}`
  );
}

/** El epoch de un `datetime-local`, en la hora del equipo. `null` si no parsea. */
function localInputToEpoch(text, tz) {
  const match = /^(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2})$/.exec(text ?? "");
  if (!match) return null;
  const [, year, month, day, hours, minutes] = match;
  const utc = Date.UTC(
    Number(year),
    Number(month) - 1,
    Number(day),
    Number(hours),
    Number(minutes),
  );
  return Math.floor(utc / 1000) - tz * 3600;
}

function editorTz() {
  return monthView.data?.tz ?? lastEvents?.tz ?? lastCalendar?.tz ?? 0;
}

function showEditorError(message) {
  const box = $("evErr");
  box.hidden = !message;
  if (message) box.textContent = message;
}

function paintEditorAllDay() {
  $("evStart").disabled = editor.allDay;
  $("evEnd").disabled = editor.allDay;
  $("evStartLabel").textContent = editor.allDay ? "Día" : "Empieza";
  $("evEndLabel").textContent = editor.allDay ? "Hasta" : "Termina";
  $("calEditDelete").hidden = !editor.id;
}

/**
 * Abre el editor. Sin evento es un alta en el día elegido del mes (o en hoy si el
 * dueño está mirando la agenda) de 09:00 a 10:00: un horario que existe, que no
 * pisa nada y que se corrige en un toque.
 */
function openEditor(event) {
  const tz = editorTz();
  editor = {
    id: event?.id ?? "",
    etag: event?.etag ?? "",
    allDay: Boolean(event?.allDay),
    deleteArmed: false,
  };
  $("calEditTitle").textContent = editor.id ? "Editar evento" : "Nuevo evento";
  $("evSummary").value = event?.summary ?? "";
  $("evLocation").value = event?.location ?? "";
  $("evAllDay").checked = editor.allDay;

  if (event) {
    $("evStart").value = epochToLocalInput(event.startEpoch ?? 0, tz);
    $("evEnd").value = epochToLocalInput(event.endEpoch ?? event.startEpoch ?? 0, tz);
  } else {
    const dayIndex = calendarView === "month" && monthView.data
      ? monthView.selected
      : localDayIndex(lastEvents?.dayStart > 0 ? lastEvents.dayStart : Math.floor(Date.now() / 1000), tz);
    const dayStart = dayIndex * 86400 - tz * 3600;
    $("evStart").value = epochToLocalInput(dayStart + 9 * 3600, tz);
    $("evEnd").value = epochToLocalInput(dayStart + 10 * 3600, tz);
  }

  $("calEditDelete").textContent = "✕";
  showEditorError(null);
  paintEditorAllDay();
  setCalendarView("editor");
  $("evSummary").focus();
}

function closeEditor() {
  const back = monthView.data ? "month" : "day";
  setCalendarView(back);
  editor = { id: "", etag: "", allDay: false, deleteArmed: false };
}

/** Los campos del formulario, ya validados. `failure` dice qué falta. */
function readEditor() {
  const tz = editorTz();
  const summary = $("evSummary").value.trim();
  const location = $("evLocation").value.trim();
  let startEpoch = localInputToEpoch($("evStart").value, tz);
  let endEpoch = localInputToEpoch($("evEnd").value, tz);
  if (startEpoch === null || endEpoch === null) {
    return { failure: "Escribí cuándo empieza y cuándo termina" };
  }
  if (editor.allDay) {
    // Un evento de todo el día es el día entero, y el equipo guarda el último
    // segundo que cubre: Google's all-day end is exclusive and the device's model
    // already speaks that language.
    const dayStart = localInputToEpoch(`${$("evStart").value.slice(0, 10)}T00:00`, tz);
    const dayEnd = localInputToEpoch(`${$("evEnd").value.slice(0, 10)}T00:00`, tz);
    if (dayStart === null || dayEnd === null) {
      return { failure: "Revisá los días del evento" };
    }
    startEpoch = dayStart;
    endEpoch = dayEnd + 86400 - 1;
  }
  if (endEpoch <= startEpoch) {
    return { failure: "El evento tiene que terminar después de empezar" };
  }
  return {
    event: {
      id: editor.id,
      etag: editor.etag,
      summary,
      location,
      startEpoch,
      endEpoch,
      allDay: editor.allDay,
    },
  };
}

async function saveEditor() {
  const { event, failure } = readEditor();
  if (failure) {
    showEditorError(failure);
    return;
  }
  showEditorError(null);
  const save = $("evSave");
  save.disabled = true;
  try {
    if (editor.id) await invoke("panel_event_update", { event });
    else await invoke("panel_event_create", { event });
    const month = currentMonth();
    setCalendarView("month");
    await loadMonth(month.year, month.month);
    await loadCalendar();
  } catch (error) {
    // La frase la escribe el equipo y dice qué pasó de verdad: "cambió en otro
    // lado", "el permiso es de sólo lectura", "ya no existe". No se reescribe.
    showEditorError(error?.message ?? "No pude guardar el evento");
  } finally {
    save.disabled = false;
  }
}

/**
 * Borrar pide dos toques. Es la única acción del popover que no se puede
 * deshacer, y un ✕ de 30 px al lado del de volver es un blanco que se toca sin
 * querer.
 */
async function deleteEditor() {
  if (!editor.id) return;
  if (!editor.deleteArmed) {
    editor.deleteArmed = true;
    $("calEditDelete").textContent = "¿Borrar?";
    $("calEditDelete").classList.add("is-armed");
    return;
  }
  $("calEditDelete").disabled = true;
  try {
    await invoke("panel_event_delete", { id: editor.id, etag: editor.etag });
    const month = currentMonth();
    setCalendarView("month");
    await loadMonth(month.year, month.month);
    await loadCalendar();
  } catch (error) {
    showEditorError(error?.message ?? "No pude borrar el evento");
    editor.deleteArmed = false;
    $("calEditDelete").textContent = "✕";
    $("calEditDelete").classList.remove("is-armed");
  } finally {
    $("calEditDelete").disabled = false;
  }
}

function wireEditor() {
  $("btnCalNew").addEventListener("click", () => openEditor(null));
  $("calEditBack").addEventListener("click", closeEditor);
  $("evCancel").addEventListener("click", closeEditor);
  $("calEditor").addEventListener("submit", (formEvent) => {
    formEvent.preventDefault();
    saveEditor();
  });
  $("calEditDelete").addEventListener("click", deleteEditor);
  $("evAllDay").addEventListener("change", (inputEvent) => {
    editor.allDay = inputEvent.target.checked;
    if (editor.allDay) {
      // El día que el dueño ya eligió es el que vale: el tilde no mueve la fecha,
      // sólo la vuelve un día entero.
      $("evStart").value = `${$("evStart").value.slice(0, 10)}T00:00`;
      $("evEnd").value = `${$("evEnd").value.slice(0, 10)}T23:59`;
    }
    editor.deleteArmed = false;
    paintEditorAllDay();
    showEditorError(null);
  });
}


/** Pinta el estado del botón y el ancho de la losa sin mover la ventana. */
function paintPopoverSize(expanded) {
  popoverExpanded = Boolean(expanded);
  document.querySelector(".win-wrap").classList.toggle("is-expanded", popoverExpanded);
  const button = $("btnCalAgenda");
  button.textContent = popoverExpanded ? "Achicar" : "Agenda";
  button.setAttribute("aria-pressed", popoverExpanded ? "true" : "false");
  button.title = popoverExpanded ? "Volver al tamaño chico" : "Ver la agenda del día";
}

/**
 * Agranda o achica la ventana. El redimensionado y el reposicionamiento los
 * hace Rust (`popover_expand`): el frontend no puede mover la ventana sin
 * permiso de Tauri, y la esquina inferior derecha la cuida el nativo.
 */
async function setPopoverExpanded(expanded) {
  // Abierto en un navegador para iterar diseño no hay a quién pedirle la
  // ventana: se cambia sólo la clase, que es lo que se quiere ver.
  if (!invoke) {
    paintPopoverSize(expanded);
    return;
  }
  const button = $("btnCalAgenda");
  button.disabled = true;
  try {
    const size = await invoke("popover_expand", { expanded });
    paintPopoverSize(size?.expanded ?? expanded);
  } catch (error) {
    setOnline(false, "Error", error?.message);
  } finally {
    button.disabled = false;
  }
}

async function loadPopoverSize() {
  if (!invoke) return;
  try {
    const size = await invoke("popover_state");
    paintPopoverSize(size?.expanded);
    // El pin también viene de la preferencia: el botón tiene que nacer como el
    // dueño lo dejó, no como arranca el HTML.
    const pin = $("btnPin");
    pin.setAttribute("aria-pressed", size?.pinned ? "true" : "false");
    await win.setAlwaysOnTop?.(Boolean(size?.pinned));
  } catch {
    // El tamaño es cosmético: si el store no contesta, arranca chico.
  }
}

// ── ciclo de vida ───────────────────────────────────────────────────────────

async function refresh() {
  if (!connection) {
    setOnline(false, "Offline", "—");
    renderScreens();
    renderFocus();
    renderLight();
    return;
  }
  try {
    status = await invoke("device_status");
    setOnline(true, "En línea", connection.port === 80 ? connection.host : `${connection.host}:${connection.port}`);
    renderScreens();
    renderFocus();
    adoptLight();
    renderLight();
    await loadCalendar();
  } catch (error) {
    // Un fallo no borra el último estado bueno: se marca sin conexión y se dice
    // por qué. Los tiles quedan deshabilitados porque no hay a quién mandarles.
    status = null;
    setOnline(false, "Caído", error?.message ?? "—");
    renderScreens();
    renderFocus();
    renderLight();
  }
}

function hide() {
  win.hide();
}

function wireCaption() {
  $("btnHide").addEventListener("click", hide);
  $("btnClose").addEventListener("click", hide);

  // El pin no es un adorno: fijado, el popover no se esconde al hacer clic
  // afuera; suelto, sí. Quien decide es el proceso principal (lo consulta cuando
  // la ventana pierde el foco), así que el estado se manda y se persiste, no se
  // guarda acá.
  const pin = $("btnPin");
  pin.addEventListener("click", async () => {
    const pinned = pin.getAttribute("aria-pressed") !== "true";
    pin.setAttribute("aria-pressed", pinned ? "true" : "false");
    if (!invoke) return;
    try {
      const saved = await invoke("popover_pin", { pinned });
      pin.setAttribute("aria-pressed", saved ? "true" : "false");
    } catch (error) {
      // Si no se pudo guardar, el tilde vuelve a donde estaba: un pin que no
      // fija nada es peor que no tenerlo.
      pin.setAttribute("aria-pressed", pinned ? "false" : "true");
      setOnline(false, "Error", error?.message);
    }
  });

  // Escape esconde el popover: es la salida que espera cualquiera que abrió una
  // ventana sin decoración y no encuentra una cruz.
  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape") {
      if (wizardOpen && connection) closeWizard();
      else hide();
    }
  });
}

function wireWizard() {
  $("wizardForm").addEventListener("submit", submitWizard);
  $("wizCancel").addEventListener("click", closeWizard);
  $("connPill").addEventListener("click", openWizard);
  $("manualToggle").addEventListener("click", () => {
    const open = $("manualToggle").getAttribute("aria-expanded") === "true";
    setManualOpen(!open);
    if (!open) $("wizAddr").focus();
  });
  $("scanCancel").addEventListener("click", cancelDiscovery);
  $("scanRetry").addEventListener("click", () => startDiscovery());
  $("scanConnect").addEventListener("click", () => connectSelectedBuddy());
  // El menú de la bandeja no puede dibujar el formulario: pide abrir el
  // asistente, que vive acá.
  listen?.("buddy://setup", () => openWizard());
}

function wirePanel() {
  $("btnPanel").addEventListener("click", async () => {
    if (!status) return;
    try {
      await invoke("open_panel");
    } catch (error) {
      setOnline(false, "Error", error?.message);
    }
  });
}

async function boot() {
  renderScreens();
  renderFocus();
  renderLight();
  wireCaption();
  wireWizard();
  wireFocus();
  wireLight();
  wireCalendar();
  wireEditor();
  wirePanel();
  await loadPopoverSize();

  if (!invoke) {
    setOnline(false, "Sin conexión", "—");
    return;
  }

  try {
    connection = await invoke("connection_load");
  } catch {
    connection = null;
  }

  if (!connection) {
    setOnline(false, "Offline", "—");
    openWizard();
    return;
  }

  setOnline(false, "Conectando", connection.host);
  await refresh();

  // Diez segundos: el mismo ritmo que usa la landing del equipo. Con el
  // temporizador corriendo se apura a cinco, que es el único número que el dueño
  // mira cambiar.
  setInterval(() => {
    // Una ventana escondida no obliga al equipo a contestar nada.
    if (document.hidden || wizardOpen) return;
    refresh();
  }, 5000);
}

boot();
