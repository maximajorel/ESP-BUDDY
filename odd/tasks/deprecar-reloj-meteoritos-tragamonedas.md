# Deprecar Reloj, Meteoritos, Tragamonedas y clima

Se sacan tres pantallas/módulos del ESP32 (Reloj, Meteoritos, Tragamonedas) y el
clima; el reloj chico pasa a la esquina superior derecha de la cara de Sofía y se
limpian los menús de la bandeja y del panel web.

## Specs

- **S1** — «Vamos a deprecar del esp32:

  Reloj
  meteorito
  tragamonedas

  Esos modulos los sacaremos.»

  Se eliminan del firmware las pantallas Reloj, Meteoritos (meteorito) y
  Tragamonedas, con sus entradas de menú, APIs, récords, mocks, tests y docs
  propias.
- **S2** — «Pero el reloj en realidad lo pondremos en la esquina superior derecha
  de la carita, de sofi. chico, en donde se ubican los puntos suspensivos cuando
  sofi piensa por ejemplo»

  El reloj chico (HH:MM, 24 h) se dibuja en la esquina superior derecha de la
  cara de Sofía, el mismo lugar de los puntos suspensivos del HUD de cuando
  piensa.
- **S3** — «y bueno del software tray tambien tendriamos que sacar las opciones
  del menu, como desde la web UI»

  Las opciones de menú de Reloj, Tragamonedas y Meteoritos desaparecen de la app
  de bandeja (tray) y de la UI web (panel y entrada pública del ESP32).
- **S4** — «Sacar el clima también» — «Se elimina weather.*, su API y su sección
  del panel, junto con el reloj.»

  El clima (Open-Meteo) se elimina completo: módulos `weather_*`, endpoints,
  resumen en `/api/status`, sección del panel, mock, tests y docs.

## Tasks

- T1 | S1, S2, S4 | inline | firmware: sacar pantallas Reloj/Meteoritos/Tragamonedas y clima, registrar 4 pantallas nuevas con migración NVS, reloj chico en el HUD de Sofía, refactor de steer/calibración para la pelotita, tests y docs | commit 36b807e
- T2 | S1, S3, S4 | inline | panel web ESP32 + mock: sacar tiles/menú/registros/clima, actualizar iconos e IDs, `make pack` y `web_assets.h` | commit 0d9e5f2
- T3 | S3 | inline | bandeja: sacar opciones Reloj/Tragamonedas/Meteoritos del fallback y fixtures/tests Rust y preview | commit 2117bd5
- T4 | S1, S2, S3, S4 | inline | verificación: `make test`, `make pack`/assets, `make build`, `cargo test`, y reporte de lo no verificable en placa | verificado; ver L6 (sin código propio)

## Log

- L1 — Pedido original: «Vamos a deprecar del esp32:

  Reloj
  meteorito
  tragamonedas

  Esos modulos los sacaremos.

  Pero el reloj en realidad lo pondremos en la esquina superior derecha de la
  carita, de sofi. chico, en donde se ubican los puntos suspensivos cuando sofi
  piensa por ejemplo»
- L2 — Corrección/ampliación: «y bueno del software tray tambien tendriamos que
  sacar las opciones del menu, como desde la web UI»
- L3 — Decisión del dueño sobre el clima: «Sacar el clima también» (se elimina
  `weather.*`, su API y su sección del panel, junto con el reloj).
- L4 — Contrato técnico: ids contiguos `SCREEN_NETWORK=0`, `SCREEN_MUSIC=1`,
  `SCREEN_BUDDY=2`, `SCREEN_SETTINGS=3`, `SCREEN_COUNT=4`; nombres por defecto
  `RED, MUSICA, SOFIA, CONFIG`; orden por defecto identidad; arranque en RED.
  Migración NVS única con clave `scrV`=2: filtra el orden viejo de 7 pantallas,
  remapea nombres `sn3..sn6` → `sn0..sn3`, borra `sn4..sn6` viejos y desplaza la
  máscara de sleep 3 bits. El blob `cfg` de `Settings` no cambia de tamaño.
- L5 — Contrato técnico: reloj puro en `buddy_clock.h` (`HH:MM` 24 h desde epoch +
  `tzOffsetHours`, se niega sin NTP) con test de host; se dibuja en la esquina
  HUD (escala 1) y los avisos activos del HUD (pensando, ask, ok, evento, link
  caído) conservan prioridad y tapan el reloj. Se mantiene la calibración de
  inclinación (`SteerCalibration`, wizard de CONFIG y pelotita); se quitan sólo
  las funciones propias del juego de meteoritos.
- L6 — Cierre y evidencia: rama `feat/deprecar-reloj-meteoritos`. Commits de trabajo: `36b807e` (firmware, 73 archivos, +623/−3732; supera la guía de ~400 líneas porque borra 20 módulos y tests exclusivos), `0d9e5f2` (panel web + mock + `web_assets.h`), `2117bd5` (bandeja). `make pack` regeneró `web_assets.h` (7 archivos, 185956 bytes). `python3 tools/run_tests.py`: **45 passed, 0 failed**, incluido `web_assets.h` round-trip, `screen_layout_test`, `buddy_clock_test`, `admin_auth_test` y `screen_sleep_test`. `cargo test` en `tray_buddy/src-tauri` (cargo de Windows): **86 passed, 0 failed**. `arduino-cli compile` con el FQBN real: **OK**, sketch 1 683 838 bytes (53 %), globales 78 020 bytes (23 %). No se flasheó (requiere autorización explícita del dueño): la verificación visible en placa (`dump`, reloj en el rincón, migración NVS real) queda pendiente. Los cambios ajenos sin commitear en `tray_buddy/` (`preview.js`, `styles.css`, Cargo, README, etc.) se preservaron intactos; sólo se commitearon los hunks propios en esos dos archivos.
- L7 — Prueba en placa (debido a la autorización de flashear del dueño): compilado con el FQBN real (1 684 506 bytes, 53 %) y flasheado por COM5; `Hash of data verified` en todas las secciones. La primera lectura en placa detectó un bug real de la migración: `slpMask` se guarda con `putUChar` y `getBytesLength` devuelve 0 para ese escalar, así que la máscara vieja (0x49 = 73) no se había desplazado. Corregido con `s_prefs.isKey("slpMask")` y versión de layout 3 (repite sólo el desplazamiento de máscara en placas ya migradas, sin tocar orden/nombres), con `make test` verde y reflasheo. Evidencia del probe `tools/probes/deprecar_pantallas.txt`: `/api/status` devuelve `screen:2 SOFIA`, `order:[2,1,0,3]` (orden viejo migrado), `names:["RED","MUSICA","SOFIA","CONFIG"]`, `time.synced:true`, `timeoutMask:9`; el `dump 4` muestra la cara completa y `fbpix 280 8 40 20` muestra los píxeles `46d4` del reloj chico en `y015..y021` (esquina superior derecha).