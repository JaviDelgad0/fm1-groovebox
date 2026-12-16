/*
 * RITMO-8 — motor de groovebox de samples (portable)
 * Licencia: GPL-3.0-or-later
 */
#include "rt8_engine.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

const char *const rt8_param_names[RT8_P_COUNT] = {
    "SMP", "TUNE", "STRT", "LEN", "ATK", "DEC", "CUT", "RES", "LVL", "DRV"
};
const char *const rt8_cond_names[RT8_C_COUNT] = {
    "---", "%", "A:B", "FILL", "!FIL", "1ST", "!1ST", "PRE", "!PRE"
};

static const uint8_t default_params[RT8_P_COUNT] = {
    0,    /* SAMPLE */
    64,   /* TUNE: sin transponer */
    0,    /* START */
    127,  /* LENGTH: entero */
    0,    /* ATTACK: inmediato */
    127,  /* DECAY: mantener mientras dure el sample */
    127,  /* CUTOFF: filtro abierto */
    0,    /* RESO */
    100,  /* LEVEL */
    0     /* DRIVE */
};

/* ---------- utilidades ---------- */

RT8_AUDIO_CODE static uint32_t rng_next(rt8_engine *e)
{
    uint32_t x = e->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return e->rng = x;
}

static float norm(uint8_t v) { return (float)v / 127.0f; }

/* Saturación suave (aproximación de tanh, barata y estable). */
RT8_AUDIO_CODE static float soft_clip(float x)
{
    if (x > 3.0f) x = 3.0f;
    if (x < -3.0f) x = -3.0f;
    return x * (27.0f + x * x) / (27.0f + 9.0f * x * x);
}

/* ---------- inicialización ---------- */

void rt8_init(rt8_engine *e, uint32_t sample_rate)
{
    memset(e, 0, sizeof *e);
    e->sr = sample_rate;
    e->rng = 0x1234567u;
    e->pat.length = 16;
    e->pat.tempo_x10 = 1200;
    e->pat.swing = 50;

    /* Tablas (aquí sí se puede usar la librería matemática). */
    for (int i = 0; i < 49; i++)
        e->tab_pitch[i] = powf(2.0f, (float)(i - 24) / 12.0f);
    for (int v = 0; v < 128; v++) {
        float n = (float)v / 127.0f;
        float fc = 20.0f * powf(1000.0f, n);
        float fmax = 0.45f * (float)sample_rate;
        if (fc > fmax) fc = fmax;
        e->tab_cut[v] = tanf((float)M_PI * fc / (float)sample_rate);
        float att_s = 0.0005f + n * n * n * 2.0f;
        e->tab_att[v] = 1.0f / (att_s * (float)sample_rate);
        float dec_s = 0.01f + n * n * n * 4.0f;     /* hasta -60 dB */
        e->tab_dec[v] = (v >= 127) ? 1.0f
                       : expf(logf(0.001f) / (dec_s * (float)sample_rate));
    }
    for (int t = 0; t < RT8_TRACKS; t++) {
        memcpy(e->pat.tracks[t].params, default_params, RT8_P_COUNT);
        e->pat.tracks[t].params[RT8_P_SAMPLE] = (uint8_t)t;
    }
}

void rt8_set_sample(rt8_engine *e, int slot, const int16_t *data,
                    uint32_t len, uint32_t sample_rate)
{
    if (slot < 0 || slot >= RT8_SLOTS) return;
    e->slots[slot].data = data;
    e->slots[slot].len = len;
    e->slots[slot].sample_rate = sample_rate ? sample_rate : e->sr;
}

void rt8_play(rt8_engine *e)
{
    e->playing = 1;
    e->step = 0;
    e->loop = 0;
    e->step_clock = 0.0f;
    memset(e->last_cond, 0, sizeof e->last_cond);
}

void rt8_stop(rt8_engine *e) { e->playing = 0; }
void rt8_set_fill(rt8_engine *e, int on) { e->fill = on ? 1 : 0; }

/* ---------- edición ---------- */

static rt8_step *get_step(rt8_engine *e, int t, int s)
{
    if (t < 0 || t >= RT8_TRACKS || s < 0 || s >= RT8_MAX_STEPS) return 0;
    return &e->pat.tracks[t].steps[s];
}

void rt8_set_trig(rt8_engine *e, int t, int s, int on)
{
    rt8_step *st = get_step(e, t, s);
    if (st) st->on = on ? 1 : 0;
}

void rt8_set_cond(rt8_engine *e, int t, int s, rt8_cond c, int a, int b)
{
    rt8_step *st = get_step(e, t, s);
    if (!st) return;
    st->cond = (uint8_t)c;
    st->cond_a = (uint8_t)a;
    st->cond_b = (uint8_t)b;
}

int rt8_set_lock(rt8_engine *e, int t, int s, rt8_param p, int v)
{
    rt8_step *st = get_step(e, t, s);
    if (!st || p >= RT8_P_COUNT) return -1;
    if (v < 0) v = 0;
    if (v > 127) v = 127;
    for (int i = 0; i < st->nlocks; i++)      /* ¿ya existe? se reemplaza */
        if (st->lock_param[i] == p) { st->lock_val[i] = (uint8_t)v; return 0; }
    if (st->nlocks >= RT8_MAX_LOCKS) return -1;
    st->lock_param[st->nlocks] = (uint8_t)p;
    st->lock_val[st->nlocks] = (uint8_t)v;
    st->nlocks++;
    return 0;
}

void rt8_clear_locks(rt8_engine *e, int t, int s)
{
    rt8_step *st = get_step(e, t, s);
    if (st) st->nlocks = 0;
}

/* ---------- voz ---------- */

RT8_AUDIO_CODE static void voice_start(rt8_engine *e, rt8_voice *v, const uint8_t *p)
{
    int slot = p[RT8_P_SAMPLE] % RT8_SLOTS;
    const rt8_sample *smp = &e->slots[slot];
    if (!smp->data || smp->len < 2) { v->active = 0; return; }

    for (int i = 0; i < RT8_P_COUNT; i++) v->p[i] = p[i];
    v->data = smp->data;

    /* Afinación: ±24 semitonos, y corrección si el sample tiene otra
       frecuencia de muestreo distinta a la de salida. */
    int semis = (int)p[RT8_P_TUNE] - 64;
    if (semis > 24) semis = 24;
    if (semis < -24) semis = -24;
    v->inc = e->tab_pitch[semis + 24] * (float)smp->sample_rate / (float)e->sr;

    float len = (float)(smp->len - 1);
    v->pos = len * (float)p[RT8_P_START] / 128.0f;
    float rest = len - v->pos;
    v->end = v->pos + (p[RT8_P_LENGTH] >= 127 ? rest : rest * norm(p[RT8_P_LENGTH]));
    if (v->end <= v->pos + 1.0f) v->end = v->pos + 1.0f;

    /* Envolvente AD. Curva cúbica para tener precisión en valores bajos. */
    v->env_att = e->tab_att[p[RT8_P_ATTACK] & 127];
    v->env_dec = e->tab_dec[p[RT8_P_DECAY] & 127];   /* 127: sin caída */
    v->env = (p[RT8_P_ATTACK] == 0) ? 1.0f : 0.0f;
    v->env_stage = (p[RT8_P_ATTACK] == 0) ? 1 : 0;

    /* Filtro paso bajo de variable de estado (tipo "TPT"). Estable
       incluso con cambios bruscos, que es lo que hacen los p-locks. */
    float g = e->tab_cut[p[RT8_P_CUTOFF] & 127];
    v->k = 2.0f - 1.95f * norm(p[RT8_P_RESO]);
    v->a1 = 1.0f / (1.0f + g * (g + v->k));
    v->a2 = g * v->a1;
    v->a3 = g * v->a2;
    v->ic1 = v->ic2 = 0.0f;

    float l = norm(p[RT8_P_LEVEL]);
    v->gain = l * l;
    v->drive = 1.0f + norm(p[RT8_P_DRIVE]) * 8.0f;
    v->active = 1;
}

RT8_AUDIO_CODE static float voice_tick(rt8_voice *v)
{
    if (!v->active) return 0.0f;

    uint32_t i = (uint32_t)v->pos;
    float frac = v->pos - (float)i;
    float s0 = v->data[i];
    float s1 = (v->pos + 1.0f < v->end) ? v->data[i + 1] : s0;
    float x = (s0 + (s1 - s0) * frac) * (1.0f / 32768.0f);

    v->pos += v->inc;
    if (v->pos >= v->end) v->active = 0;

    /* filtro */
    float v3 = x - v->ic2;
    float v1 = v->a1 * v->ic1 + v->a2 * v3;
    float v2 = v->ic2 + v->a2 * v->ic1 + v->a3 * v3;
    v->ic1 = 2.0f * v1 - v->ic1;
    v->ic2 = 2.0f * v2 - v->ic2;
    float y = v2;

    /* saturación */
    if (v->drive > 1.0f)
        y = soft_clip(y * v->drive) / soft_clip(v->drive);

    /* envolvente */
    if (v->env_stage == 0) {
        v->env += v->env_att;
        if (v->env >= 1.0f) { v->env = 1.0f; v->env_stage = 1; }
    } else {
        v->env *= v->env_dec;
        if (v->env < 0.0001f) v->active = 0;
    }
    return y * v->env * v->gain;
}

RT8_AUDIO_CODE void rt8_trigger(rt8_engine *e, int t, const rt8_step *st)
{
    if (t < 0 || t >= RT8_TRACKS) return;
    uint8_t p[RT8_P_COUNT];
    for (int i = 0; i < RT8_P_COUNT; i++) p[i] = e->pat.tracks[t].params[i];
    if (st)
        for (int i = 0; i < st->nlocks && i < RT8_MAX_LOCKS; i++)
            if (st->lock_param[i] < RT8_P_COUNT)
                p[st->lock_param[i]] = st->lock_val[i];
    voice_start(e, &e->voice[t], p);
}

/* ---------- secuenciador ---------- */

RT8_AUDIO_CODE static int eval_cond(rt8_engine *e, int t, const rt8_step *st)
{
    int r;
    switch (st->cond) {
    case RT8_C_NONE:      return 1;
    case RT8_C_PRE:       return e->last_cond[t];
    case RT8_C_NOT_PRE:   return !e->last_cond[t];
    case RT8_C_PROB: {
        int pct = st->cond_a ? st->cond_a : 50;
        r = (int)(rng_next(e) % 100u) < pct;
        break;
    }
    case RT8_C_RATIO: {
        int b = st->cond_b ? st->cond_b : 1;
        int a = st->cond_a ? st->cond_a : 1;
        if (a > b) a = b;
        r = (int)(e->loop % (uint32_t)b) == a - 1;
        break;
    }
    case RT8_C_FILL:      r = e->fill; break;
    case RT8_C_NOT_FILL:  r = !e->fill; break;
    case RT8_C_FIRST:     r = e->loop == 0; break;
    case RT8_C_NOT_FIRST: r = e->loop != 0; break;
    default:              return 1;
    }
    e->last_cond[t] = (uint8_t)r;
    return r;
}

RT8_AUDIO_CODE static float step_duration(const rt8_engine *e, int step)
{
    float bpm = (float)e->pat.tempo_x10 / 10.0f;
    if (bpm < 30.0f) bpm = 30.0f;
    float base = (float)e->sr * 60.0f / bpm / 4.0f;   /* semicorchea */
    float sw = (float)e->pat.swing / 100.0f;
    if (sw < 0.5f) sw = 0.5f;
    if (sw > 0.75f) sw = 0.75f;
    return (step & 1) ? base * 2.0f * (1.0f - sw) : base * 2.0f * sw;
}

RT8_AUDIO_CODE static void run_step(rt8_engine *e)
{
    int s = e->step;
    for (int t = 0; t < RT8_TRACKS; t++) {
        const rt8_track *tr = &e->pat.tracks[t];
        const rt8_step *st = &tr->steps[s];
        if (!st->on) continue;
        if (!eval_cond(e, t, st)) continue;
        if (tr->mute) continue;
        rt8_trigger(e, t, st);
    }
    e->step_clock += step_duration(e, s);
    int len = e->pat.length ? e->pat.length : 16;
    if (len > RT8_MAX_STEPS) len = RT8_MAX_STEPS;
    if (++e->step >= len) { e->step = 0; e->loop++; }
}

RT8_AUDIO_CODE static float render_one(rt8_engine *e)
{
    if (e->playing) {
        e->step_clock -= 1.0f;
        while (e->step_clock <= 0.0f) run_step(e);
    }
    float mix = 0.0f;
    for (int t = 0; t < RT8_TRACKS; t++) mix += voice_tick(&e->voice[t]);
    return soft_clip(mix * 0.7f);                  /* -1..1 */
}

void rt8_render(rt8_engine *e, int16_t *out, int n)
{
    for (int i = 0; i < n; i++)
        out[i] = (int16_t)(render_one(e) * 32767.0f);
}

RT8_AUDIO_CODE void rt8_render_q23(rt8_engine *e, int32_t *out, int frames)
{
    for (int i = 0; i < frames; i++) {
        int32_t y = (int32_t)(render_one(e) * 8388607.0f);
        out[2 * i] = y;
        out[2 * i + 1] = y;
    }
}
