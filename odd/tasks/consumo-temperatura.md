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
| T1 | S1 | inline: doc con la foto medida del equipo en reposo | — |
| T2 | S4 | inline: `tools/probes/power.txt` y la tabla en `docs/ARCHITECTURE.md` | — |
| T3 | S2,S3 | inline: `power_policy.h` puro + test, lazo (delay y CPU) | — |
| T4 | S2 | inline: transposición del panel por tiles + test diferencial + `-O2` | — |
| T5 | S2,S3 | inline: modem sleep con `wifips` y campo `ps=` en `temp` | — |
| T6 | S2 | inline: IMU a ODR bajo y LED que no repinta el mismo color | — |
| T7 | S2 | inline: cadencia de dibujo por etapa de sueño (puro + test) | — |
| T8 | S1,S3 | hardware: flash autorizado, `buddydraw`/`temp` antes y después | — |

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
