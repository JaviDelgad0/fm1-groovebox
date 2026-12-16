/*
 * RITMO-8 — motor de groovebox de samples para el M-VAVE FM-1
 * ------------------------------------------------------------
 * Este archivo es portable: no depende del hardware ni del SDK.
 * El mismo código se compila en el ordenador (para probar y oír
 * resultados en WAV) y, más adelante, dentro del firmware del FM-1.
 *
 * Ideas de flujo de trabajo inspiradas en los grooveboxes de pasos
 * clásicos (pistas de samples, parameter locks, trigs condicionales),
 * con diseño, nombres y código propios.
 *
 * Licencia: GPL-3.0-or-later
 */
#ifndef RT8_ENGINE_H
#define RT8_ENGINE_H

#include <stdint.h>

#define RT8_TRACKS      8    /* pistas */
#define RT8_MAX_STEPS   64   /* longitud máxima de patrón */
#define RT8_MAX_LOCKS   4    /* parameter locks por paso */
#define RT8_SLOTS       16   /* huecos de sample */

/* Parámetros de cada pista. Todos van de 0 a 127, como en MIDI. */
typedef enum {
    RT8_P_SAMPLE = 0, /* qué hueco de sample suena (0..15)            */
    RT8_P_TUNE,       /* afinación: 64 = original, ±24 semitonos        */
    RT8_P_START,      /* punto de inicio dentro del sample              */
    RT8_P_LENGTH,     /* cuánto del sample suena (127 = entero)         */
    RT8_P_ATTACK,     /* ataque de la envolvente de volumen             */
    RT8_P_DECAY,      /* caída de la envolvente (127 = mantener)        */
    RT8_P_CUTOFF,     /* corte del filtro paso bajo                     */
    RT8_P_RESO,       /* resonancia del filtro                          */
    RT8_P_LEVEL,      /* volumen de la pista                            */
    RT8_P_DRIVE,      /* saturación                                     */
    RT8_P_COUNT
} rt8_param;

/* Condiciones de trig. */
typedef enum {
    RT8_C_NONE = 0,   /* suena siempre                                  */
    RT8_C_PROB,       /* suena con probabilidad a % (1..100)            */
    RT8_C_RATIO,      /* a:b → suena en la vuelta a de cada b vueltas   */
    RT8_C_FILL,       /* solo con el modo fill activado                 */
    RT8_C_NOT_FILL,   /* solo sin fill                                  */
    RT8_C_FIRST,      /* solo en la primera vuelta tras dar a play      */
    RT8_C_NOT_FIRST,  /* todas menos la primera                         */
    RT8_C_PRE,        /* si la última condición de la pista fue cierta  */
    RT8_C_NOT_PRE,    /* si la última condición de la pista fue falsa   */
    RT8_C_COUNT
} rt8_cond;

typedef struct {
    uint8_t on;                         /* hay trig en este paso         */
    uint8_t cond;                       /* rt8_cond                      */
    uint8_t cond_a, cond_b;             /* argumentos de la condición    */
    uint8_t nlocks;                     /* cuántos p-locks se usan       */
    uint8_t lock_param[RT8_MAX_LOCKS];  /* rt8_param bloqueado           */
    uint8_t lock_val[RT8_MAX_LOCKS];    /* valor para este paso          */
} rt8_step;

typedef struct {
    uint8_t  params[RT8_P_COUNT];
    rt8_step steps[RT8_MAX_STEPS];
    uint8_t  mute;
} rt8_track;

typedef struct {
    rt8_track tracks[RT8_TRACKS];
    uint8_t   length;     /* pasos por vuelta (1..64), por defecto 16 */
    uint16_t  tempo_x10;  /* tempo en décimas de BPM: 1200 = 120.0   */
    uint8_t   swing;      /* 50 = recto, hasta 75                     */
} rt8_pattern;

typedef struct {
    const int16_t *data;         /* PCM de 16 bits, o bien...           */
    const uint8_t *ulaw;         /* ...µ-law de 8 bits (la mitad de sitio) */
    uint32_t       len;          /* en muestras                         */
    uint32_t       sample_rate;  /* frecuencia a la que se grabó         */
} rt8_sample;

/* Estado interno de la voz de cada pista (una voz por pista). */
typedef struct {
    uint8_t  active;
    uint8_t  p[RT8_P_COUNT];     /* parámetros de esta nota (con locks) */
    const int16_t *data;
    const uint8_t *ulaw;
    float    pos, inc, end;
    float    env, env_att, env_dec;
    uint8_t  env_stage;          /* 0 ataque, 1 caída                   */
    float    a1, a2, a3, k;      /* coeficientes del filtro             */
    float    ic1, ic2;           /* estado del filtro                   */
    float    gain, drive, drive_gain;
} rt8_voice;

/* En el firmware, el código que corre dentro de la interrupción de audio
 * tiene que vivir en RAM (la flash puede estar ocupada grabando). El SDK
 * del FM-1 define esa sección; en el ordenador estas macros no hacen nada. */
#if defined(__GCC_PI32V2__) && !defined(RT8_AUDIO_CODE)
#include "fm1.h"
#define RT8_AUDIO_CODE FM1_AUDIO_CODE
#endif
#ifndef RT8_AUDIO_CODE
#define RT8_AUDIO_CODE
#endif

typedef struct {
    uint32_t    sr;              /* frecuencia de salida                */
    /* Tablas precalculadas en rt8_init: así el audio no llama a la
       librería matemática (que en el FM-1 vive en flash). */
    float tab_pitch[49];         /* -24..+24 semitonos                 */
    float tab_cut[128];          /* coeficiente g del filtro           */
    float tab_att[128];          /* incremento del ataque por muestra  */
    float tab_dec[128];          /* multiplicador de caída por muestra */
    int16_t tab_ulaw[256];       /* decodificación µ-law               */
    float tab_drive[128];        /* compensación de volumen de DRV     */
    float inv_sr;                /* 1 / sr                              */
    float step_even, step_odd;   /* duración de pasos pares/impares     */
    uint16_t timing_tempo;       /* tempo y swing con que se calcularon */
    uint8_t  timing_swing;
    rt8_pattern pat;
    rt8_sample  slots[RT8_SLOTS];
    rt8_voice   voice[RT8_TRACKS];

    uint8_t  playing, fill;
    uint8_t  step;               /* paso actual                         */
    uint8_t  step_shown;         /* último paso que ha sonado (para la UI) */
    uint32_t loop;               /* vueltas completadas desde play      */
    float    step_clock;         /* muestras que faltan para el paso    */
    uint8_t  last_cond[RT8_TRACKS];
    uint32_t rng;
} rt8_engine;

void rt8_init(rt8_engine *e, uint32_t sample_rate);
void rt8_set_sample(rt8_engine *e, int slot, const int16_t *data,
                    uint32_t len, uint32_t sample_rate);
void rt8_set_sample_ulaw(rt8_engine *e, int slot, const uint8_t *data,
                         uint32_t len, uint32_t sample_rate);
uint8_t rt8_ulaw_encode(int16_t pcm);

void rt8_play(rt8_engine *e);
/* Recalcula la duración de los pasos. Llamar tras cambiar tempo o swing
   (desde el bucle de control, nunca desde el audio). */
void rt8_update_timing(rt8_engine *e);
void rt8_stop(rt8_engine *e);
void rt8_set_fill(rt8_engine *e, int on);

/* Edición del patrón */
void rt8_set_trig(rt8_engine *e, int track, int step, int on);
void rt8_set_cond(rt8_engine *e, int track, int step,
                  rt8_cond c, int a, int b);
int  rt8_set_lock(rt8_engine *e, int track, int step,
                  rt8_param p, int value);   /* 0 ok, -1 sin hueco */
void rt8_clear_locks(rt8_engine *e, int track, int step);

/* Disparo manual (por ejemplo desde las teclas o desde MIDI) */
void rt8_trigger(rt8_engine *e, int track, const rt8_step *step_or_null);

/* Genera n muestras mono de 16 bits (para pruebas en el ordenador). */
void rt8_render(rt8_engine *e, int16_t *out, int n);

/* Genera n frames estéreo intercalados (I/D) en formato Q23, que es lo
 * que pide la salida de audio del FM-1. */
RT8_AUDIO_CODE void rt8_render_q23(rt8_engine *e, int32_t *out, int frames);

extern const char *const rt8_param_names[RT8_P_COUNT];
extern const char *const rt8_cond_names[RT8_C_COUNT];

#endif
