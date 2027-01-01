# Detección del Buddy en la red (tray_buddy + firmware)

El Buddy se anuncia por mDNS en la red local y la app de bandeja lo encuentra
sola; la pantalla implementa `design/tray-deteccion/01-wizard-que-busca.html`
(estados buscando / encontrado / nada encontrado) con el ingreso manual de IPv4
y puerto como fallback. Al final se regenera el instalador NSIS.

---

## Specs

### S1 — Detección automática en la misma red

> "Tengo una duda, ¿se puede con el programa que hicimos para Windows hacer que
> autodetecte en la red que yo estoy conectado el Esp treinta y dos para que no
> tenga que ingresar manualmente el IP?"

Consecuencia: si el ESP32 está conectado a la misma red que la PC, la app de
Windows lo encuentra sin que el usuario tipee la IPv4. Cada candidato se valida
con `GET /api/status` antes de ofrecerse; el ingreso manual de dirección y puerto
sigue disponible como fallback.

### S2 — mDNS en las dos puntas

> "lo que yo quiero es que, si el esp treinta y dos está conectado en la misma
> red que estoy yo. It is detectable at the end of the red, the program of
> Windows."

Consecuencia: el firmware publica por mDNS un hostname único derivado del MAC
(`espbuddy-xxxxxx.local`) y el servicio `_espbuddy._tcp` en el puerto 80 con TXT
`name` (el SSID del AP, p. ej. `ESP32-GADGET-3F2A9C`) y `mac` (`AA:BB:CC` de los
últimos tres bytes), solo mientras la estación tiene IP (`buddy_mdns.h` +
`net.cpp`). La app consulta `_espbuddy._tcp.local` por DNS-SD con un socket UDP
propio, sin sumar crates (`discovery.rs`), reenvía la consulta a mitad de
camino, parsea PTR/SRV/TXT/A con compresión y arma la lista con nombre, IPv4,
puerto y MAC; la UI la obtiene con `invoke("discover_buddies", { timeoutMs })`.

### S3 — La pantalla del artboard 01, con fallback manual

> "el último punto del plan sería diseñar la pantalla para esta detección,
> digamos, que tenga como fallback. El ingresar la dirección y pez por cualquier
> cosa."
>
> "ahí te dije cuál implementar" — artboard elegido:
> `design/tray-deteccion/01-wizard-que-busca.html`.

Consecuencia: el wizard actual conserva su tarjeta y sus campos, y suma:
- tarjeta de estado `--sky` con "Buscando en tu red…", barra de barrido y
  "Cancelar búsqueda";
- lista de equipos encontrados (nombre, IP, puerto, MAC), selección con
  `aria-pressed`, botón "Conectar con este Buddy";
- estado sin resultados: "No encontré ningún Buddy", ayuda del router aislado y
  "Buscar de nuevo";
- enlace `aria-expanded` "Ingresar la dirección a mano" que despliega los campos
  IPv4 y Puerto de siempre y conecta por `connection_save`;
- los errores del firmware/transporte se muestran en `.wizard-err`;
- solo tokens de `design/system.md` §1, `prefers-reduced-motion` respetado.

### S4 — Instalador NSIS actualizado

> "Y luego dejame el instalador actualizado."

Consecuencia: `npm run build` en `tray_buddy/` produce el instalador en
`tray_buddy/src-tauri/target/release/bundle/nsis/` con este cambio dentro.

### S5 — Deuda técnica: icono de bandeja dinámico

> "el icono ahora es amarillo del tray y me gustaría que sea dinámico según el
> color de los ojos" — "para dejarlo como deuda técnica."

Consecuencia: queda registrado en `docs/TECH-DEBT.md` con la evidencia
(`main.rs:221` carga `icons/tray.png` fijo). No se implementa en este cambio.

### S6 — Descubrimiento por IPv4 alcanzable, sin depender de la misma LAN

> "Mira ahí instalé una nueva versión y no lo autodetecta, sin embargo yo tengo
> el ip cuatro y. Si hace Ping: ... 192.168.100.75 ..."
>
> "Claro, ese es un problema que estoy viendo, que por ejemplo el Esp no tiene
> compatibilidad con redes de cinco gigahertz, pero mi notebook sí. Y también yo,
> por ejemplo, tengo tiles que es lo cosa por el estilo... es alcanzar a través
> del IPv4 porque hice el ping entonces no entiendo por qué tendría que moverme
> de red si tranquilamente lo podría detectar automáticamente o tal vez incluso
> podría ser no sólo con wifi, sino también híbrido con Bluetooth"
>
> "Elegí vos cual crees que sea la mejor solución que abargue todo el requisito
> que yo tengo. Que es el descubrimiento por red, sin importar si tengo
> Tailscale. Si estoy en otra red wifi, pero dentro del mismo entorno, digamos.
> Donde la Ipv4 sea descubrible."

Causa raíz medida: la PC está en `192.168.2.0/24` (Wi-Fi) y la placa en
`192.168.100.75` (`VICTORWIFI`, 2.4 GHz), alcanzable solo por la ruta de subnet
router de Tailscale (`192.168.100.0/24 -> 100.100.100.100`). mDNS es link-local
(multicast `224.0.0.251:5353`) y no cruza ese límite; además el multicast de
Windows sale por la interfaz equivocada (Tailscale) cuando hay varias.

Consecuencia: la búsqueda combina tres fuentes y deduplica por host+puerto:
1. **mDNS por cada interfaz IPv4 local**: una consulta por interfaz con
   `IP_MULTICAST_IF` fijado a esa interfaz (así no se va por Tailscale cuando
   corresponde el Wi-Fi), con el bit QU, y respuestas unicast.
2. **Sondeo unicast HTTP de subredes privadas alcanzables**: enumera las rutas
   IPv4 del sistema (incluidas las inyectadas por Tailscale) con
   `GetIpForwardTable2`, se queda con prefijos RFC1918 con longitud >= 24
   (máximo ~254 hosts por prefijo y tope global de hosts), excluye las IPs
   propias, y consulta `GET http://<ip>:80/api/status` con timeout corto y
   concurrencia acotada. Acepta solo respuestas JSON con `firmware ==
   "esp32-gadget"` y arma `DiscoveredBuddy { name: ap.ssid o fallback, host:
   sta.ip, port: 80, mac: AA:BB:CC de los últimos tres bytes de sta.mac }`.
   No escanea rangos públicos ni `100.64.0.0/10` (CGNAT de Tailscale).
3. **Último equipo guardado**: si hay `connection` en el store, se prueba esa
   IP:puerto primero (con su puerto guardado); si responde, se lista aunque el
   sondeo de subredes no lo alcance.

El comando `discover_buddies` corre mDNS y sondeo en paralelo, espera a ambos
con el timeout pedido, une y deduplica. La UI no cambia: sigue mostrando
"Buscando en tu red…" y la lista de encontrados. Solo agregar dependencia directa
`socket2` si hace falta para `IP_MULTICAST_IF` (ya está en el lockfile vía
Tauri) y features de `windows-sys` para IP Helper (`Win32_NetworkManagement_IpHelper`,
`Win32_Networking_WinSock`).

---

## Tasks

- T1 — Firmware: `buddy_mdns.h` puro + test host; `net.cpp` anuncia `_espbuddy._tcp` con TXT `name`/`mac` al tener IP — S1, S2 — hecho (implementado en paralelo en este worktree; `make test` y `make build` verificados por el parent) — —
- T2 — Rust: `discovery.rs` (consulta DNS-SD, parser con compresión, ensamblado, tests), comando `discover_buddies` y registro en `main.rs` — S1, S2 — hecho (en paralelo; verificado por el parent con cargo test) — —
- T3 — UI: wizard con tarjeta `--sky`, estados buscando/encontrados/nada/cancelado, lista seleccionable, toggle manual, estilos y a11y — S3 — hecho (en paralelo; `node --check` y preview verificados) — —
- T4 — Arnés `tools/preview.js` modo detección (`search|found|none`), docs y verificación final — S1–S4 — hecho — —
- T5 — Instalador NSIS actualizado con `npm run build` — S4 — hecho — —
- T7 — Rust: mDNS por interfaz + sondeo unicast de rutas privadas alcanzables + último equipo, con tests — S6 — hecho — —
- T8 — Verificación (cargo test + vivo contra 192.168.100.75) e instalador NSIS actualizado — S4, S6 — hecho — —
- T6 — Registrar la deuda técnica del icono de bandeja — S5 — hecho (`docs/TECH-DEBT.md`) — —

## Log

- L1 (verbatim): "Tengo una duda, ¿se puede con el programa que hicimos para
  Windows hacer que autodetecte en la red que yo estoy conectado el Esp treinta y
  dos para que no tenga que ingresar manualmente el IP?"
- L2 (verbatim, decisión de ruta): "lo que yo quiero es que, si el esp treinta y
  dos está conectado en la misma red que estoy yo. It is detectable at the end of
  the red, the program of Windows."
- L3 (verbatim, diseño): "Vamos a diseñar la pantallita esa, dale, así que lanza
  una sesión de gentle design para que de esa forma pueda indicarte ahí
  visualmente qué cosas quiero ajustar, dando un par de propuestas siempre
  siguiendo el lineamiento de diseño que tenemos para este programa".
  Diseño en `design/tray-deteccion/`: `01-wizard-que-busca.html` (elegido),
  `02-lista-de-equipos.html` y `03-la-cara-busca.html` (alternativas).
- L4 (verbatim, deuda técnica): "el icono ahora es amarillo del tray y me
  gustaría que sea dinámico según el color de los ojos" — "es para dejarlo como
  deuda técnica." Registrado en `docs/TECH-DEBT.md`.
- L5 (verbatim, cierre): "ahí te dije cuál implementar y hagamos el plan
  completo, ¿te parece? con todo lo que es la búsqueda y eso. Y luego dejame el
  instalador actualizado."
- L6: `design/tray-deteccion/01-wizard-que-busca.html` entregado con `gentle_design implement` y marcado `in_progress`; los otros dos tableros quedan como alternativas.
- L7 (evidencia): `make test` 46 passed (incluye `buddy_mdns_test`); firmware compilado con arduino-cli 3.3.12 (`net.cpp` con `const char*` explícitos por la ambigüedad de sobrecargas de `addServiceTxt`) y flasheado a COM5 por la sesión paralela; `cargo test` 92 passed / 0 failed (6 tests nuevos de `discovery`); `node --check` OK; preview `detect search|found|none` verificado en Chrome headless con los textos del artboard; instalador NSIS `tray_buddy/src-tauri/target/release/bundle/nsis/Buddy_0.2.0_x64-setup.exe` (1.959.126 bytes, 01:10 local). `npm run build` desde WSL falla por el módulo nativo Linux del CLI de Tauri; funciona vía `cmd.exe /c` en Windows.
- Nota de trabajo en paralelo: el firmware, `discovery.rs`, el comando `discover_buddies` y el wizard de `ui/` fueron escritos en este mismo worktree por otra sesión concurrente con el contrato `_espbuddy._tcp` / `discover_buddies`; este documento (`deteccion-buddy.md`) y `tray-deteccion.md` describen el mismo trabajo. La verificación y el instalador corrieron después sobre ese árbol.
- L8 (verbatim, falla reportada): "Mira ahí instalé una nueva versión y no lo autodetecta, sin embargo yo tengo el ip cuatro y. Si hace Ping: ... 192.168.100.75 ...". Diagnóstico: PC en 192.168.2.0/24 y placa en 192.168.100.75 alcanzable solo por Tailscale; sonda mDNS Windows = 0 respuestas; multicast sale por interfaz Tailscale.
- L9 (verbatim, decisión): "Elegí vos cual crees que sea la mejor solución que abargue todo el requisito que yo tengo. Que es el descubrimiento por red, sin importar si tengo Tailscale. Si estoy en otra red wifi, pero dentro del mismo entorno, digamos. Donde la Ipv4 sea descubrible." → S6: mDNS por interfaz + sondeo unicast de rangos privados alcanzables + último equipo.
- L10 (evidencia S6): `cargo test` 98 passed / 0 failed (6 tests nuevos: filtro de rutas RFC1918, generación de candidatos con topes y auto-exclusión, parseo de `/api/status`, sonda HTTP contra un `TcpListener` local, merge/dedupe/orden). Prueba viva con el equipo real: con la conexión guardada (`192.168.100.75:80`, presente en `%APPDATA%\ar.esp32gadget.buddy\config.json`) `discover_buddies` devuelve `[{name:"ESP Maxi", host:"192.168.100.75", port:80, mac:"35:DA:38"}]`. En ese momento Tailscale estaba en NoState y no había ruta `192.168.100.0/24`: el ping sale por el gateway `192.168.2.1`; por eso el sondeo de rutas solo ve `192.168.2.0/24` y la detección sin equipo guardado necesita que exista una ruta/anuncio de esa subred o que la PC esté en la misma LAN (mDNS). Instalador nuevo: `Buddy_0.2.0_x64-setup.exe`, 1.971.361 bytes, 01:28:33.
- Nota de commits: el worktree tiene trabajo sin commitear de otros frentes
  (hermes-chat, etc.); no se commitea en este cambio para no capturar WIP ajeno.
