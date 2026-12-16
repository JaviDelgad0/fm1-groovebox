# RITMO-8

Groovebox de samples para el M-VAVE FM-1: 8 pistas, secuenciador de pasos,
parameter locks y trigs condicionales. Inspirado en el flujo de trabajo de
los grooveboxes de pasos clásicos, con nombre, interfaz, código y sonidos propios.

Proyecto personal, no comercial. Licencia GPL-3.0-or-later.
Los samples del kit se generan por síntesis con `tools/make_kit.py` (CC0).

## Controles en el FM-1 (v0.2)

| Control | Qué hace |
|---|---|
| 16 teclas blancas | Pasos 1-16 de la pista elegida (pulsar = poner/quitar) |
| 8 primeras teclas negras | Elegir pista y oírla |
| GLO + tecla negra | Silenciar / activar pista |
| OCT- / OCT+ | Pista anterior / siguiente |
| PLAY | Play / stop |
| REC (mantener) | FILL |
| SELECT | Mueve el cursor por los 10 parámetros de la pista |
| PRESETS | Cambia el valor del parámetro seleccionado |
| ALGORITHM | Acceso directo a TUNE |
| Knobs 1-4 | Acceso directo a DEC / CUT / RES / LVL |
| Mantener paso + rueda | Parameter lock en ese paso |
| Mantener paso + EDIT | Cambia la condición del paso (%, A:B, FILL, 1ST, PRE...) |
| Mantener paso + LFO | Borra locks y condición del paso |
| HOME + SELECT / ALGORITHM / Knob 1 | Tempo / swing / longitud del patrón |
| Potenciómetro | Volumen general |

En v0.1 el patrón no se guarda al apagar.

## Estructura

| Carpeta | Qué hay |
|---|---|
| `core/` | El motor (C portable). Es lo que irá dentro del firmware. |
| `host/` | Programa de prueba que toca un patrón y lo guarda en WAV. |
| `tools/` | `make_kit.py`: genera el kit de 8 sonidos. |
| `samples/` | El kit generado (32 kHz, mono, 16 bits). |
| `firmware/` | Lo que se añade o cambia en el firmware oficial: interfaz (`app/rt8/rt8_ui.c`), kit integrado y la línea de audio en `app/board/audio.c`. |
| `fm1open/` | Kit oficial FM1 Open V14 de M-VAVE, sin modificar. |

## Probarlo en el Mac

Abre Terminal en esta carpeta y ejecuta:

```
cc -O2 -std=c99 -o demo host/demo.c core/rt8_engine.c -lm
./demo samples demo.wav
open demo.wav
```

(Si `cc` pide instalar las "Command Line Tools" de Xcode, acepta.)
Para regenerar el kit: `python3 tools/make_kit.py samples`.

## Qué hace ya el motor

- 8 pistas, una voz por pista, cada una con su sample.
- Por pista: SMP (sample), TUNE (±24 semitonos), STRT (inicio), LEN (longitud),
  ATK/DEC (envolvente), CUT/RES (filtro paso bajo), LVL (volumen), DRV (saturación).
- Patrones de 1 a 64 pasos, tempo y swing.
- Hasta 4 parameter locks por paso: cualquier parámetro puede cambiar en un paso concreto.
- Condiciones de trig: probabilidad `%`, `A:B`, `FILL`, `!FIL`, `1ST`, `!1ST`, `PRE`, `!PRE`.

## Lo que sabemos del FM-1 (por el kit oficial FM1 Open V14, en `fm1open/`)

- Audio: 44 118 Hz estéreo, bloques de 128 frames en formato Q23 dentro de una
  interrupción. `app/board/audio.c` llama a `fm1_engine_render()`; ahí es donde
  entrará `rt8_render_q23()`.
- El código de audio debe estar en RAM y no puede llamar a nada que viva en
  flash. Por eso el motor usa tablas precalculadas y no llama a la librería
  matemática al sonar.
- CPU con coma flotante de precisión simple. RAM total ≈ 512 KB.
- Pantalla de 240×240, 27 teclas, 14 botones, 7 encoders y un potenciómetro
  (`sdk/include/fm1.h`).
- Samples: banco en flash de unos 456 KB a 32 kHz, comprimido en SEA, con
  decodificador en el SDK (`fm1_sea.h`). La web oficial ya sabe subir samples
  a ese banco, y podemos aprovecharla.
- Compilar requiere Windows x64, PowerShell y el compilador PI32v2 r3 de JieLi.

## Hoja de ruta

1. ~~Motor portable + demo en WAV~~
2. ~~Motor listo para la interrupción de audio (tablas, salida Q23)~~
3. ~~Compilación en la nube con GitHub Actions (toolchain JieLi para Linux)~~
4. Lectura de samples SEA directamente desde flash, por trozos.
5. ~~v0.1: motor RITMO-8 sonando en el FM-1 con interfaz propia~~ (pendiente de probar en el aparato)
6. Guardar patrones en la flash.
6. Reutilizar la web oficial para subir samples.
