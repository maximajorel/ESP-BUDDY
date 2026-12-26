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

- T1 | S1, S2, S4 | writer | firmware: sacar pantallas Reloj/Meteoritos/Tragamonedas y clima, registrar 4 pantallas nuevas con migración NVS, reloj chico en el HUD de Sofía, refactor de steer/calibración para la pelotita, tests y docs | commit pendiente
- T2 | S1, S3, S4 | writer | panel web ESP32 + mock: sacar tiles/menú/registros/clima, actualizar iconos e IDs, `make pack` y `web_assets.h` | commit pendiente
- T3 | S3 | writer | bandeja: sacar opciones Reloj/Tragamonedas/Meteoritos del fallback y fixtures/tests Rust y preview | commit pendiente
- T4 | S1, S2, S3, S4 | inline | verificación: `make test`, `make pack`/assets, `make build`, `cargo test`, y reporte de lo no verificable en placa | commit pendiente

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
