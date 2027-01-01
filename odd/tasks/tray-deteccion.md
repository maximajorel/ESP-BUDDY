# Detección del Buddy en la red local (mDNS) — tray

Implementación del artboard `design/tray-deteccion/01-wizard-que-busca.html`
(«El wizard que ya está, ahora busca») en el stack real: firmware del equipo
(anuncio mDNS), app de bandeja en Rust (descubrimiento) y webview (wizard con
tarjeta de estado y fallback manual plegable).

## Specs

S1. El wizard busca solo al abrirse — verbatim del artboard (estado 01): «Buscando en tu red», «Suele tardar unos segundos.», botón «Cancelar búsqueda». El formulario manual arranca plegado tras el toggle «Ingresar la dirección a mano» (`aria-expanded="false"`).

S2. Equipos encontrados — verbatim (estado 02): «Encontré 2 en tu red», «Elegí cuál es el tuyo.». Cada fila es un botón seleccionable (`aria-pressed`) con nombre (`ESP32-GADGET-3F2A9C`) y detalle `192.168.0.42 · :80 · 3F:2A:9C`; la fila elegida lleva la píldora «En tu red». Acción principal: «Conectar con este Buddy».

S3. Nada encontrado y fallback manual — verbatim (estado 03): «No encontré ningún Buddy», «Puede que el router tenga la red aislada.», botón «Buscar de nuevo». El toggle manual abierto muestra la ayuda «La IPv4 está en la pantalla del equipo, en la sección de red.», los campos «Dirección IPv4» y «Puerto», el error en español («No encontré el equipo en 192.168.4.1:80.»), el botón «Conectar» y la nota «El puerto de fábrica es 80. La dirección se guarda en este equipo y se puede cambiar después.». Conectar valida contra el equipo antes de guardar (comportamiento actual de `connection_save`).

S4. Descubrimiento real por mDNS — verbatim del brief: «detectar el ESP32 solo en la red local (mDNS) en lugar de tipear la IPv4, con el ingreso manual de dirección y puerto como fallback». El firmware anuncia `_espbuddy._tcp` en el puerto 80 con TXT `name` (`apSsid`) y `mac` (últimos 3 bytes de la MAC en mayúsculas, `AA:BB:CC`); la app de bandeja consulta y arma la lista con nombre, IPv4, puerto y MAC.

S5. Sistema de diseño y accesibilidad — paleta y tipografía de `design/system.md` §1 (`--paper`, `--sky`, `--mist`, `--ink`, `--mint`, `--violet`), radios §5 (`--r-card`, `--r-in`, `--r-pill`), sin gradientes ni `box-shadow`, foco visible `2px --violet`, texto negro sobre stickers (`--ink` sobre `--ember`), y `prefers-reduced-motion` apaga la barra de barrido y los puntos animados.

S6. Arnés de preview — `tools/preview.js` suma un modo de detección con los tres estados del wizard (buscando, encontrados, nada encontrado) usando el contrato real de `discover_buddies`.

## Tasks

| ID | Qué | Specs | Ruta | Commit |
| --- | --- | --- | --- | --- |
| T1 | Firmware: `buddy_mdns.h` puro + test host; `net.cpp` anuncia `_espbuddy._tcp` con TXT `name`/`mac` al obtener IP | S4 | firmware | — |
| T2 | Tray Rust: módulo `discovery.rs` (consulta DNS-SD + parser con compresión + ensamblado), comando `discover_buddies`, tests unitarios | S4 | tray | — |
| T3 | Tray UI: wizard con tarjeta `--sky`, estados buscando/encontrados/ninguno, lista seleccionable, toggle manual, estilos y a11y | S1-S3, S5 | tray | — |
| T4 | Arnés `tools/preview.js` modo detección + docs (`tray_buddy/README.md`) + verificación | S6 | tray/docs | — |

## Log

L1 (pedido original, verbatim): «Implement the design artboard design/tray-deteccion/01-wizard-que-busca.html»

L2: El artboard es `design/tray-deteccion/01-wizard-que-busca.html` («El wizard que ya está, ahora busca»); brief de `design/tray-deteccion/design.json`: detectar por mDNS con ingreso manual como fallback. Sin documento ODD previo: se crea este.

L3 (implementación): Contrato mDNS: el firmware anuncia `_espbuddy._tcp` en el puerto 80 con host `espbuddy-xxxxxx` (últimos 3 bytes de la MAC, minúsculas) y TXT `name=<apSsid>` y `mac=AA:BB:CC` (últimos 3 bytes en mayúsculas). La app consulta PTR con bit QU a 224.0.0.251:5353 desde un puerto efímero (sin crates nuevos, parser DNS propio con compresión) y expone el comando Tauri `discover_buddies(timeoutMs)`. El wizard muestra la tarjeta `--sky` con barra `--mint`, lista de equipos seleccionable, "Cancelar búsqueda", "Buscar de nuevo" y el fallback manual plegable; con cero resultados o error abre el manual. `tools/preview.js` suma `detect search|found|none`.

L4 (evidencia): `python3 tools/run_tests.py` → 46 passed (incluye `buddy_mdns_test`); `cargo test` en `tray_buddy/src-tauri` (cargo de Windows desde WSL) → 92 passed, 0 failed (incluye los 5 tests de `discovery`); preview headless de los tres estados verificado por DOM y captura (`detect-search/found/none.png`), y regresión del popover `day` OK.
L5 (interacción en headless): en `detect found` clickear la segunda fila mueve `aria-pressed` a `false,true` y la píldora «En tu red»; el toggle manual abre el formulario y en estado con equipos no muestra la ayuda de la IPv4. En `detect search`, «Cancelar búsqueda» deja «Búsqueda cancelada» con el manual abierto y «Buscar de nuevo» visible (corregido: antes quedaba oculto).

L6 (firmware): `arduino-cli compile` + `upload` a COM5 → `COMPILE_OK`, `Wrote 1723328 bytes (1071899 compressed)`, `Hash of data verified`, `UPLOAD_OK`. El primer build falló por ambigüedad de sobrecargas de `MDNS.addServiceTxt` en el core 3.3.12; se resolvió con tipos `const char *` explícitos. El equipo anuncia `_espbuddy._tcp` en el puerto 80 con TXT `name` y `mac`.
