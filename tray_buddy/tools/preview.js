#!/usr/bin/env node
// Arnés de verificación de las dos ventanas de la app, sin Tauri y sin la placa.
//
// Copia la UI a un directorio temporal, inyecta un `window.__TAURI__` de mentira
// y te imprime la URL y los comandos de Chrome headless: `--dump-dom` para leer
// el HTML resultante y `--screenshot` para mirarlo.
//
//   node tray_buddy/tools/preview.js day          # escenarios del popover
//   node tray_buddy/tools/preview.js chat         # ventana de Sofía
//
// Escenarios del popover: day (default), tomorrow, old (firmware sin
// dayStart/dayEnd), empty, unauthorized, session (401), busy (24 eventos),
// multiday, late-night y after-tomorrow (la próxima cita es un día después de
// mañana).
//
// El reloj se congela en las 10:20 (o 23:50 en `late-night`) del día de hoy en
// -03, así el atenuado de "ya terminó" y las secciones salen iguales sin
// importar cuándo se corre. No es una prueba de la app compilada: lo que
// verifica es el render de la UI con el contrato del equipo.
//
// `chat` hace lo mismo con `ui/chat.html`: `chat_state` configurado, un
// `chat_probe` sano y un `listen` que reproduce el guion de eventos de
// `buddy://chat` (pensando, herramienta, dos deltas y una aprobación).

const fs = require("node:fs");
const path = require("node:path");

const SCENARIOS = [
  "day",
  "tomorrow",
  "old",
  "empty",
  "unauthorized",
  "session",
  "busy",
  "multiday",
  "late-night",
  "after-tomorrow",
];

const UI = path.resolve(__dirname, "..", "ui");
// Dentro del repo y en una carpeta ignorada (`.build-*`): el Chrome de Windows
// no puede leer los temporales de WSL, y el repo vive en /mnt/c.
const ROOT = path.resolve(__dirname, "..", "..");

const mode = process.argv[2] ?? "day";
if (mode === "chat") chat();
else if (mode === "detect") detect(process.argv[3] ?? "found");
else popover(mode);

/** La misma ruta como la ve Windows, para el `file://` del Chrome de Windows. */
function windowsPath(target) {
  const mounted = target.match(/^\/mnt\/([a-z])\/(.*)$/);
  const plain = mounted ? `${mounted[1].toUpperCase()}:/${mounted[2]}` : target;
  return "file:///" + encodeURI(plain);
}

function freshDir(name) {
  const dir = path.join(ROOT, ".build-preview", name);
  fs.rmSync(dir, { recursive: true, force: true });
  fs.mkdirSync(dir, { recursive: true });
  return dir;
}

// ── popover ────────────────────────────────────────────────────────────────

function popover(scenario) {
  if (!SCENARIOS.includes(scenario)) {
    console.error(`Escenario desconocido: ${scenario}`);
    console.error(`Disponibles: ${SCENARIOS.join(", ")}, chat`);
    process.exit(2);
  }

  const OUT = freshDir("ui");
  // `tokens.css` va primero: es la única copia del `:root` y sin ella el
  // popover se queda sin un solo color.
  for (const file of ["index.html", "app.js", "styles.css", "tokens.css"]) {
    fs.copyFileSync(path.join(UI, file), path.join(OUT, file));
  }

  const html = fs
    .readFileSync(path.join(OUT, "index.html"), "utf8")
    .replace(
      '<script src="app.js"></script>',
      '<script src="fixtures.js"></script>\n<script src="app.js"></script>',
    );
  fs.writeFileSync(path.join(OUT, "index.html"), html);

  // Los datos: el mismo contrato que `GET /api/calendar*` y `/api/status`.
  const TZ = -3;
  const nowSec = Math.floor(Date.now() / 1000);
  const local = nowSec + TZ * 3600;
  const DAY_START = local - (local % 86400) - TZ * 3600;
  const DAY_END = DAY_START + 86400;
  const LATE = scenario === "late-night" || scenario === "after-tomorrow";
  const NOW = LATE ? DAY_START + 23 * 3600 + 50 * 60 : DAY_START + 10 * 3600 + 20 * 60;

  const ev = (summary, location, start, end, leadMin, allDay = false) => ({
    summary,
    location,
    startEpoch: start,
    endEpoch: end,
    leadMin,
    allDay,
  });
  const payload = (events) => ({
    ok: true,
    tz: TZ,
    dayStart: DAY_START,
    dayEnd: DAY_END,
    count: events.length,
    events,
  });

  const TODAY_ALLDAY = ev("Feriado municipal", "", DAY_START, DAY_END, -1, true);
  const TOMORROW_ALLDAY = ev("Feriado provincial", "", DAY_END, DAY_END + 86400, -1, true);
  const TOMORROW_TIMED = ev("Cumpleaños de Ana", "", DAY_END + 10 * 3600, DAY_END + 11 * 3600, 30);
  const DAY_EVENTS = [
    TODAY_ALLDAY,
    ev("Daily con el equipo", "Meet", DAY_START + 8 * 3600, DAY_START + 8 * 3600 + 2700, 5),
    ev("Revisión de la app", "Oficina", DAY_START + 10 * 3600, DAY_START + 11 * 3600, 10),
    ev("Turno con la Dra. Paz", "Consultorio", DAY_START + 15 * 3600, DAY_START + 16 * 3600, 20),
  ];

  const bus = [];
  for (let i = 0; i < 24; i++) {
    const start = DAY_START + i * 3600;
    bus.push(ev(`Compromiso ${i + 1}`, i % 3 ? "Sala 2" : "", start, start + 2700, 10));
  }

  const FIXTURES = {
    day: payload([...DAY_EVENTS, TOMORROW_TIMED]),
    tomorrow: payload([TODAY_ALLDAY, TOMORROW_ALLDAY, TOMORROW_TIMED]),
    old: { ...payload([...DAY_EVENTS, TOMORROW_TIMED]), dayStart: 0, dayEnd: 0 },
    empty: payload([]),
    unauthorized: payload([]),
    session: null,
    busy: payload(bus),
    multiday: payload([
      ev("Feriado largo", "", DAY_START - 86400, DAY_END, -1, true),
      ev("Guardia nocturna", "Sanatorio", DAY_START - 2 * 3600, DAY_START + 2 * 3600, 10),
      ev("Cena de cierre", "", DAY_START + 23 * 3600, DAY_END + 2 * 3600, 20),
      ev("Reunión de mañana", "Zoom", DAY_END + 9 * 3600, DAY_END + 10 * 3600, 10),
    ]),
    // La próxima cita es un evento de todo el día de pasado mañana: la tarjeta
    // tampoco puede rotularlo "mañana".
    "after-tomorrow": payload([
      TODAY_ALLDAY,
      ev("Feriado largo", "", DAY_END + 86400, DAY_END + 2 * 86400, -1, true),
    ]),
    "late-night": payload([
      ev("Reunión de madrugada", "Zoom", DAY_END + 70 * 60, DAY_END + 130 * 60, 10),
      ev("Trámite pasado mañana", "", DAY_END + 86400 + 3600, DAY_END + 86400 + 7200, 10),
    ]),
  };

  const events = FIXTURES[scenario]?.events ?? [];
  const next = events.find((event) => event.startEpoch >= NOW - 3600);

  const fixtures = `(function () {
  const status = {
    firmware: "esp32-gadget", version: "1.0.0",
    screen: 0, screenName: "RED",
    order: [0, 1, 2, 3],
    names: ["RED", "MÚSICA", "SOFÍA", "CONFIG"],
    focus: { active: false, finished: false, seconds: 0, minutes: 0, remainingMs: 0 },
    sta: { configured: true, connected: true, ssid: "CASA", ip: "192.168.100.75", rssi: -60 },
    time: { synced: true, tz: ${TZ}, local: "—" },
    display: { brightness: 100, orientation: 1, rotationMode: "horizontal", rotationLocked: false, awake: true },
  };
  const calendar = {
    ok: true, kind: ${scenario === "unauthorized" ? '"needs_auth"' : '"ready"'},
    // El cliente OAuth está configurado; lo que falta en el escenario sin
    // autorizar es el permiso de Google, como kind: needs_auth en el equipo.
    configured: true,
    authorized: ${scenario !== "unauthorized"},
    pending: false, syncing: false,
    selectedName: "maximomajorel@gmail.com",
    fallbackLeadMin: 10, graceMin: 5, lastError: "",
    eventCount: ${events.length},
    hasNext: ${Boolean(next)},
    nextSummary: ${JSON.stringify(next?.summary ?? "")},
    nextInMin: ${next ? Math.round((next.startEpoch - NOW) / 60) : 0},
    nextLeadMin: ${next?.leadMin ?? -1},
  };
  const events = ${JSON.stringify(FIXTURES[scenario])};
  const auth = () => { const e = new Error("Sesion requerida"); e.code = 401; throw e; };
  window.Date.now = () => ${NOW} * 1000;
  window.__TAURI__ = {
    core: {
      invoke: async (cmd) => {
        if (cmd === "connection_load") return { host: "192.168.100.75", port: 80 };
        if (cmd === "popover_state") return { expanded: true, width: 520, height: 820 };
        if (cmd === "device_status") return status;
        if (cmd === "panel_calendar") return ${scenario === "session"} ? auth() : calendar;
        if (cmd === "panel_calendar_events") return ${scenario === "session"} ? auth() : events;
        return null;
      },
    },
    event: { listen: async () => () => {} },
    window: {
      getCurrentWindow: () => ({
        hide() {}, startDragging() {},
        setAlwaysOnTop: async () => {},
        isAlwaysOnTop: async () => true,
        onFocusChanged: async () => () => {},
      }),
    },
  };
})();
`;
  fs.writeFileSync(path.join(OUT, "fixtures.js"), fixtures);

  const url = `${windowsPath(path.join(OUT, "index.html"))}#${scenario}`;
  const chrome = process.env.CHROME ?? "chrome";
  console.log(`escenario ${scenario} → ${url}`);
  console.log("");
  console.log("# HTML resultante (la agenda, los rótulos y el atenuado):");
  console.log(
    `${chrome} --headless=new --disable-gpu --allow-file-access-from-files \\\n` +
      `  --force-device-scale-factor=1 --window-size=520,820 --virtual-time-budget=4000 \\\n` +
      `  --dump-dom "${url}" > /tmp/dom-${scenario}.html`,
  );
  console.log("");
  console.log("# Captura:");
  console.log(
    `${chrome} --headless=new --disable-gpu --allow-file-access-from-files \\\n` +
      `  --force-device-scale-factor=1 --window-size=520,820 --virtual-time-budget=4000 \\\n` +
      `  --screenshot="${path.join(ROOT, ".build-preview", `agenda-${scenario}.png`)}" "${url}"`,
  );
}

// ── detección del Buddy (wizard) ───────────────────────────────────────────

function detect(state) {
  const STATES = ["search", "found", "none"];
  if (!STATES.includes(state)) {
    console.error(`Estado desconocido: ${state}`);
    console.error(`Disponibles: ${STATES.join(", ")}`);
    process.exit(2);
  }
  const OUT = freshDir("ui");
  for (const file of ["index.html", "app.js", "styles.css", "tokens.css"]) {
    fs.copyFileSync(path.join(UI, file), path.join(OUT, file));
  }
  const html = fs
    .readFileSync(path.join(OUT, "index.html"), "utf8")
    .replace(
      '<script src="app.js"></script>',
      '<script src="fixtures.js"></script>\n<script src="app.js"></script>',
    );
  fs.writeFileSync(path.join(OUT, "index.html"), html);

  // El contrato real de `discover_buddies`: lista de equipos con nombre, IPv4,
  // puerto y MAC. `search` nunca contesta, que es lo que deja la tarjeta de
  // "Buscando en tu red" en pantalla para la captura.
  const fixtures = `(function () {
  const devices = [
    { name: "ESP32-GADGET-3F2A9C", host: "192.168.0.42", port: 80, mac: "3F:2A:9C" },
    { name: "ESP32-GADGET-7C10B4", host: "192.168.0.57", port: 80, mac: "7C:10:B4" },
  ];
  const status = {
    firmware: "esp32-gadget", version: "1.0.0",
    screen: 0, screenName: "RED",
    order: [0, 1, 2, 3],
    names: ["RED", "MÚSICA", "SOFÍA", "CONFIG"],
    focus: { active: false, finished: false, seconds: 0, minutes: 0, remainingMs: 0 },
    sta: { configured: true, connected: true, ssid: "CASA", ip: "192.168.0.42", rssi: -55 },
    time: { synced: true, tz: -3, local: "—" },
    display: { brightness: 100, orientation: 1, rotationMode: "horizontal", rotationLocked: false, awake: true },
  };
  const state = ${JSON.stringify(state)};
  window.__TAURI__ = {
    core: {
      invoke: async (cmd) => {
        if (cmd === "connection_load") return null;
        if (cmd === "discover_buddies") {
          if (state === "search") return new Promise(() => {});
          return state === "found" ? devices : [];
        }
        if (cmd === "popover_state") return { expanded: true, width: 520, height: 820 };
        if (cmd === "device_status") return status;
        if (cmd === "connection_save") return { host: "192.168.0.42", port: 80 };
        return null;
      },
    },
    event: { listen: async () => () => {} },
    window: {
      getCurrentWindow: () => ({
        hide() {}, startDragging() {},
        setAlwaysOnTop: async () => {},
        isAlwaysOnTop: async () => true,
        onFocusChanged: async () => () => {},
      }),
    },
  };
})();
`;
  fs.writeFileSync(path.join(OUT, "fixtures.js"), fixtures);

  const url = windowsPath(path.join(OUT, "index.html"));
  const chrome = process.env.CHROME ?? "chrome";
  console.log(`detección ${state} → ${url}`);
  console.log("");
  console.log("# HTML resultante (tarjeta de estado, lista o fallback manual):");
  console.log(
    `${chrome} --headless=new --disable-gpu --allow-file-access-from-files \\\n` +
      `  --force-device-scale-factor=1 --window-size=520,820 --virtual-time-budget=4000 \\\n` +
      `  --dump-dom "${url}" > /tmp/dom-detect-${state}.html`,
  );
  console.log("");
  console.log("# Captura:");
  console.log(
    `${chrome} --headless=new --disable-gpu --allow-file-access-from-files \\\n` +
      `  --force-device-scale-factor=1 --window-size=520,820 --virtual-time-budget=4000 \\\n` +
      `  --screenshot="${path.join(ROOT, ".build-preview", `detect-${state}.png`)}" "${url}"`,
  );
}

// ── ventana de Sofía ───────────────────────────────────────────────────────

function chat() {
  const OUT = freshDir("chat");
  // `chat.html` enlaza los tokens, `styles.css` (el titlebar es el mismo
  // componente en las dos ventanas) y `chat.css`.
  for (const file of ["chat.html", "chat.js", "chat.css", "tokens.css", "styles.css"]) {
    fs.copyFileSync(path.join(UI, file), path.join(OUT, file));
  }

  // El guion es el contrato de `buddy://chat`: los mismos `kind` que mapea
  // `hermes` en Rust. La aprobación trae sus tres variantes reales.
  const script = [
    { kind: "thinking" },
    { kind: "tool", label: "leer_calendario" },
    { kind: "tool_done", label: "leer_calendario" },
    { kind: "delta", text: "Mañana tenés el daily a las 8" },
    { kind: "delta", text: " y la revisión a las 10." },
    {
      kind: "approval",
      command: "ssh homelab 'gcalcli agenda --start 06:00 --end 09:00'",
      choices: [
        { token: "once", label: "Una vez" },
        { token: "session", label: "Esta sesión" },
        { token: "deny", label: "Negar" },
      ],
    },
  ];

  const fixtures = `(function () {
  const scripted = ${JSON.stringify(script, null, 2)};
  // Un fingerprint de mentira a propósito: es el tripwire de S4. Si alguna
  // superficie lo pinta, la verificación lo encuentra en el DOM.
  const probe = { health: "ok", key: "ok", fingerprint: "9f2c…7ab1", error: "" };
  const state = {
    configured: true,
    baseUrl: "sofi.majorel.ar:8642",
    profile: "sofi",
    profiles: ["sofi", "dev"],
    pinned: false,
    pendingApproval: null,
  };
  const handlers = [];
  const emit = (payload) => handlers.forEach((handler) => handler({ payload }));
  window.__TAURI__ = {
    core: {
      invoke: async (cmd) => {
        if (cmd === "chat_state") return state;
        if (cmd === "chat_probe") return probe;
        if (cmd === "chat_send") return { runId: "run_preview" };
        if (cmd === "chat_connect") return { ...state, configured: true };
        if (cmd === "chat_pin") return { pinned: true };
        if (cmd === "chat_stop") return null;
        if (cmd === "chat_approve") return null;
        return null;
      },
    },
    event: {
      listen: async (name, handler) => {
        handlers.push(handler);
        if (name === "buddy://chat") {
          scripted.forEach((payload, index) => {
            setTimeout(() => emit(payload), 150 * (index + 1));
          });
        }
        return () => {};
      },
    },
    window: {
      getCurrentWindow: () => ({
        hide() {}, startDragging() {},
        setAlwaysOnTop: async () => {},
        onFocusChanged: async () => () => {},
      }),
    },
  };
})();
`;
  fs.writeFileSync(path.join(OUT, "fixtures.js"), fixtures);

  const html = fs
    .readFileSync(path.join(OUT, "chat.html"), "utf8")
    .replace(
      '<script src="chat.js"></script>',
      '<script src="fixtures.js"></script>\n<script src="chat.js"></script>',
    );
  fs.writeFileSync(path.join(OUT, "chat.html"), html);

  const url = windowsPath(path.join(OUT, "chat.html"));
  const chrome = process.env.CHROME ?? "chrome";
  console.log(`ventana chat → ${url}`);
  console.log("");
  console.log("# HTML resultante (el riel, el hilo y la barra de aprobación):");
  console.log(
    `${chrome} --headless=new --disable-gpu --allow-file-access-from-files \\\n` +
      `  --force-device-scale-factor=1 --window-size=780,648 --virtual-time-budget=4000 \\\n` +
      `  --dump-dom "${url}" > /tmp/dom-chat.html`,
  );
  console.log("");
  console.log("# Captura:");
  console.log(
    `${chrome} --headless=new --disable-gpu --allow-file-access-from-files \\\n` +
      `  --force-device-scale-factor=1 --window-size=780,648 --virtual-time-budget=4000 \\\n` +
      `  --screenshot="${path.join(ROOT, ".build-preview", "chat.png")}" "${url}"`,
  );
}
