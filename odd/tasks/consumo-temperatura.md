# Consumo y calor: auditar qué calienta el procesador en reposo y bajarlo

El equipo en reposo —pantalla SOFIA, bridge de Hermes quieto hace horas, música
sonando— está saturado: la cara cuesta ~96 ms por cuadro y el lazo la dibuja tan
rápido como puede. Esta unidad mide ese estado, ataca lo que no cambia el
producto (transposición, flags, radio, sensor, LED, cadencia del lazo) y deja
documentado lo que sí es una decisión del dueño (apagado de SOFIA, frame rate).

Branch: `dev`. No toca `tray_buddy/` ni el trabajo de Hermes que está sin commitear.

## Specs

S1. Auditoría con evidencia, verbatim: "Me gustaria que auditemos y veamos la
forma de reducir la temperatura de alguna forma". Cada fuente de calor se nombra
con su número medido o su ruta de código; lo que no se puede medir (sensor
térmico interno, que cuelga la placa) se dice como no medido.

S2. Reducir el calor sin romper el producto, verbatim: "levanta mucha temperatura
el procesador incluso cuando no le estoy hablando a sofi por Hermes". La cara, el
bridge, el panel, la música, la rotación y el juego siguen funcionando; ninguna
reducción puede cambiar lo que se ve salvo que se declare acá.

S3. El equipo sigue diciendo la verdad, verbatim: "tal vez las pantallas estan
siempre activas incluso cuando no la estoy usando, o sensores". `temp` informa
frecuencia de CPU y modem sleep, `wifips` permite volver atrás sin recompilar, y
`buddydraw` sigue siendo el número que decide la cadencia.

S4. Lo que es decisión del dueño no se cambia solo: el apagado automático de la
pantalla SOFIA (máscara guardada, hoy 0x49 = reloj, red y config) y el frame rate
de la cara despierta se documentan con su costo y no se tocan sin que el dueño lo
pida.

## Tasks

| ID | Spec | Route | Commit |
|----|------|-------|--------|
| T1 | S1 | inline: doc con la foto medida del equipo en reposo | 3f4a0fa |
| T2 | S4 | inline: `tools/probes/power.txt` y la tabla en `docs/ARCHITECTURE.md` | 3f4a0fa |
| T3 | S2,S3 | inline: `power_policy.h` puro + test, paso del lazo por estado del vidrio | 3f4a0fa |
| T4 | S2 | inline: transposición del panel por tiles + test diferencial + `-O2` | c021377 |
| T5 | S2,S3 | inline: modem sleep con `wifips` y campo `ps=` en `temp` | 3f4a0fa |
| T6 | S2 | inline: LED que no repinta el mismo color; el IMU queda en su ODR de siempre | 3f4a0fa |
| T7 | S2 | inline: cadencia de dibujo por etapa de sueño (puro + test) | 3f4a0fa |
| T8 | S1,S3 | hardware: flash autorizado, `buddydraw`/`temp` antes y después | 3f4a0fa (medición) + L6 (`verify_power` y `dark_path`) |

## Verificación pendiente

Lo que falta no se puede cerrar sin la placa conectada o sin la PC en la misma
subred que el equipo. Nada de esto se da por bueno sin el número.

0. **Lo que se puede chequear en un minuto.** ~~Pendiente~~ **Verificado el
   2026-11-29** (ver L6): `PASSED`, 0 fallas.
   `python tools/verify_power.py [COM5]`
   abre el puerto y dice PASS/FAIL sobre los números que este trabajo tiene que
   dejar: `loop=5ms` con el vidrio prendido, `ps=off` por defecto, el IMU en ~1 g,
   la cara dibujando con un costo de cuadro sano, y `wifips on|off` moviendo el
   campo. No mide calor: eso es el punto 4.
1. **Lazo apagado (50 ms).** ~~Pendiente~~ **Verificado el 2026-11-29** con
   `tools/dark_path_probe.py COM5` (ver L6): `pantalla apagada` a los 15.6 s,
   `loop=50ms` con el vidrio oscuro, `loop=5ms` después de un toque y el
   temporizador devuelto a 1800 s.
2. **Cadencia por etapa.** ~~Pendiente~~ **Verificado el 2026-11-29** con
   `tools/cadence_probe.py COM5` (ver L7): 9.3 fps despierta, 9.5 en `light` y
   6.3 en `deep`. El `deep` no llega a los 4 fps porque el `sleep_hint` del
   bridge cambia cada segundo y refresca el snapshot, así que la cara se redibuja
   por esa noticia además del gap de 250 ms.
3. **Modem sleep.** Desde la PC en la subred del equipo: `ping` y panel con
   `wifips on` y `wifips off`, y `temp` mostrando `ps=on/off`. Es el A/B que
   quedó abierto cuando la PC cambió de red. Ojo: el 2026-11-29 el enlace del
   equipo estaba en -93/-95 dBm y con un `disconnect reason 15`, así que primero
   hay que tener un link sano; con ese RSSI la prueba no dice nada.
4. **Temperatura afuera.** El sensor del chip no se usa (cuelga la placa). Se
   mide con la mano o un térmico infrarrojo, comparando el mismo estado
   (pantalla, música, minutos desde el arranque) antes y después.

## Log

L1 (verbatim): "Este esp32 que tengo con el firmware actual, que es el que esta
escrito, levanta mucha temperatura el procesador incluso cuando no le estoy
hablando a sofi por Hermes, o algo similar. \n\nMe gustaria que auditemos y
veamos la forma de reducir la temperatura de alguna forma, tal vez las pantallas
estan siempre activas incluso cuando no la estoy usando, o sensores."

L2 (medido, 2026-11-29, placa en `192.168.100.67`, consola COM5):

- `temp`: `cpu=240d  heap=105772 psram=8022224  ap=off clients=0  sta=ok rssi=-81
  mode=1  bl=55 rgb=128`.
- `buddydraw`: `frame draw=53.5ms max=1204.8ms push=42.1ms max=1186.7ms
  n=276/376`, `dance on=1 why=music playing bpm=100`.
- `buddysleep`: `stage=awake idle=58ms hint=8214.5s` — la música despierta la
  cara en cada cuadro (`screen_buddy.cpp` la trata como estímulo), así que con un
  tema sonando la cara nunca dobla.
- `/api/status`: `screenName=SOFIA`, `display.timeoutSec=1800`,
  `display.timeoutMask=73` (0x49) → SOFIA **no** está en la máscara: el vidrio
  nunca se apaga.
- `/api/spotify`: `isPlaying=true` y poll cada 3 s con la pantalla de música no
  visible; cada poll es un GET HTTPS.
- `buddy.url=https://buddy.maximajorel.com.ar`, `link=ok` → long-poll `/events`
  HTTPS permanente.
- Bridge quieto (`hint` 2.3 h) y aun así la cara se dibuja al máximo: el calor no
  depende de Hermes.

L3 (decisión): la transposición y los flags de compilación no cambian un píxel y
son la mitad del costo por cuadro; la radio y el sensor se bajan sin tocar el
producto. El apagado de SOFIA y el frame rate de la cara despierta quedan como
palanca del dueño, con números.

L4 (implementado, commiteado y flasheado con autorización del dueño). Medido en
la placa después del cambio, misma pantalla SOFIA:

- `buddydraw`: `draw=40.8ms` (era 53.5, -24 % por `-O2`) y `push=33.4..43.0ms`
  (era 42.1; la transposición por tiles sola no mostró una mejora clara, el push
  es casi todo SPI). Total por cuadro ~74 ms contra ~96 ms: **-23 % de CPU por
  cuadro**, que es el calor del estado en que el dueño lo dejó.
- `temp`: `cpu=240d` con el vidrio prendido y `ps=off` (modem sleep apagado, el
  valor de siempre).
- Trampa encontrada y corregida: en el QMI8658 el nibble alto de CTRL2 es la
  escala y el bajo el ODR (lo dice el driver viejo de `_legacy/esp_web_console`)
  y el comentario de este archivo decía lo contrario. Escribir el ODR arriba
  convirtió 4 g en 32 g: el equipo en reposo pasó de 0.98 g a 0.12 g y el `imu`
  lo cantó. Queda `(escala<<4)|0x04`, el código con el que el driver ya venía
  funcionando, y `imu` vuelve a leer ≈1 g con el giro en ruido. No se baja el ODR:
  este repo no tiene la tabla código→hertz, el sensor son ~1 mA contra ~150 mA del
  equipo, y prefiero no cambiar una tasa que no puedo medir.
- El A/B de modem sleep **no se pudo cerrar**: mientras estaba en `on` la PC de
  pruebas cambió de subred (192.168.100.x → 192.168.2.50), así que la caída de
  alcance no se le puede atribuir a la radio. Queda `off` por defecto, con
  `wifips on|off` para cerrarlo cuando la PC vuelva a la red del equipo.
- La cadencia por etapa no se pudo ejercitar en vivo: el bridge estaba caído
  (`hint=none`, `cursor=-1`), y sin link la cara no se duerme (regla existente).
  La regla está en `buddy_sleep.h` y en `tools/buddy_sleep_test.cpp`.
- La rama oscura (80 MHz / 50 ms) sigue sin verificar en placa: la máscara del
  dueño es 0x49 y SOFIA no está, el temporizador es de 1800 s y el panel no era
  alcanzable desde la PC. Receta de 30 s en `tools/probes/power.txt`.

L7 (cadencia por etapa, 2026-11-29, COM5, `tools/cadence_probe.py`):

- Despierta: **9.3 fps** con ~79 ms por cuadro (limitada por costo, no por el gap).
- `light`: **9.5 fps** (el gap de 100 ms manda) y el cuadro baja a **~47 ms**: la
  cara con los ojos cerrados dibuja la mitad.
- `deep`: **6.3 fps**. El gap de 250 ms es un piso, pero el `sleep_hint` del
  bridge cambia cada segundo y bumpea `revision`, así que hay redibujos por
  noticia encima. Aun así el CPU baja de ~735-900 ms/s a ~300 ms/s: **2.5-3×
  menos trabajo** que despierta, y eso es el calor que se ahorra cuando no la
  estás usando.
- Hallazgo para otra vuelta: `publish()` cuenta `sleepHintSec` como cambio
  visual, y no lo es (es la entrada del reloj de sueño). Sacarlo del `changed`
  ahorraría un redibujo por segundo en todas las etapas.

L6 (verificación en placa, 2026-11-29 21:20, COM5, firmware sin reclock):

- `tools/verify_power.py COM5` → **PASSED (0 fallas)**: `temp` con `ps=off` y
  `loop=5ms`, `imu` en 1.02 g, `buddydraw` con 310 cuadros en 27 s = **11.5 fps**
  y **78.7 ms por cuadro**, y `wifips on|off` moviendo el campo.
- `tools/dark_path_probe.py COM5` → **PASSED (0 fallas)**:
  `sleep: 15624ms idle >= 15s, pantalla 0, mascara 0x49` → `pantalla apagada` →
  `temp ... loop=50ms` → un `press` → `pantalla encendida` + `loop=5ms`, y el
  temporizador vuelve a 1800 s. La rama de ahorro con el vidrio apagado existe y
  no toca el PLL.
- El enlace del equipo quedó flojo (-93/-95 dBm y un `disconnect reason 15`), así
  que las tres pruebas que necesitan red — cadencia por etapa (necesita bridge),
  A/B de `wifips` y panel con `-O2` — no se pueden medir ahora. El bloqueo es el
  WiFi del equipo, no la PC.

L5 (incidente y corrección de rumbo). La verificación de la rama oscura se hizo
sin panel: `screen 0` (RELOJ está en la máscara), una sola apertura del puerto
para no reiniciar el contador y 1830 s de espera. A los 30 minutos, en el instante
en que la pantalla tenía que apagarse, el puerto serie murió:
`WriteFile failed (PermissionError(13))` y después **COM5 desapareció del
sistema** (la entrada PnP de `VID_303A` quedó en `Unknown`). Es el mismo síntoma
que el desmayo de `temperatureRead()`: la placa deja de contestar hasta
desenchufarla. La causa está en el único cambio que se aplicaba en ese momento:
`setCpuFrequencyMhz(80)`. El reloj del USB Serial/JTAG sale del mismo PLL, así que
reclocar el CPU con el USB vivo es tan mala idea como sondear el sensor térmico.

Decisión: **se elimina el cambio de frecuencia de CPU** (y el comando `cpu`, y
`power.h/.cpp`). Queda el paso del lazo (5 ms / 50 ms) y la cadencia por etapa de
sueño, que no tocan el PLL. El costo: con el vidrio apagado el CPU sigue a 240 MHz;
la ganancia de ese estado es no dibujar y despertar 20 veces por segundo en vez de
200.

Hallazgo que ordena el resto: mientras la cara se dibuja a 13.5 fps porque un
cuadro cuesta 74 ms, **abaratarlo no enfría** — el lazo dibuja más cuadros hasta
volver a saturarse (el objetivo de 20 fps se alcanza recién con el cuadro por
debajo de 50 ms). Lo que enfría el estado prendido es bajar el frame rate o apagar
la pantalla; lo que enfría el estado apagado es no dibujar y no sondear.
