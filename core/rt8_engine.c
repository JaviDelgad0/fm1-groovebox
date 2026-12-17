/*
 * RITMO-8 — motor de groovebox de samples (portable)
 * Licencia: GPL-3.0-or-later
 *
 * Regla de oro para el código marcado RT8_AUDIO_CODE (corre dentro de la
 * interrupción de audio del FM-1): nada de divisiones, librería matemática
 * ni conversiones raras, porque en el FM-1 eso se hace con funciones de
 * ayuda que viven en la flash. El script de compilación lo comprueba.
 */
#include "rt8_engine.h"
#include <string.h>

const char *const rt8_param_names[RT8_P_COUNT] = {
    "SMP", "TUNE", "STRT", "LEN", "ATK", "DEC", "SUS", "REL", "GATE",
    "FTYP", "CUT", "RES", "FENV", "FATK", "FDEC", "LVL", "DRV"
};
const char *const rt8_cond_names[RT8_C_COUNT] = {
    "---", "%", "A:B", "FILL", "!FIL", "1ST", "!1ST", "PRE", "!PRE"
};
const char *const rt8_speed_names[RT8_SPEEDS] = {
    "1/8", "1/4", "1/2", "3/4", "1", "3/2", "2"
};

const uint8_t rt8_default_params[RT8_P_COUNT] = {
    0,    /* SAMPLE */
    64,   /* TUNE: sin transponer */
    0,    /* START */
    127,  /* LENGTH: entero */
    0,    /* ATTACK: inmediato */
    64,   /* DECAY */
    127,  /* SUSTAIN: lleno (suena el sample entero) */
    20,   /* RELEASE */
    127,  /* GATE: hasta el final del sample */
    0,    /* FTYPE: paso bajo */
    127,  /* CUTOFF: abierto */
    0,    /* RESO */
    64,   /* FENV: sin envolvente */
    0,    /* FATTACK */
    40,   /* FDECAY */
    100,  /* LEVEL */
    0     /* DRIVE */
};
const uint8_t rt8_param_max[RT8_P_COUNT] = {
    RT8_SLOTS - 1, 127, 127, 127, 127, 127, 127, 127, 127,
    2, 127, 127, 127, 127, 127, 127, 127
};

/* ---------- utilidades ---------- */

static int16_t ulaw_decode(uint8_t u);

/* Matemáticas propias: la libc del FM-1 no trae powf/tanf/expf. Solo se usan
   al arrancar, para rellenar tablas. */
static float m_exp2(float x)
{
    int n = (int)x;
    if ((float)n > x) n--;                       /* floor */
    float f = (x - (float)n) * 0.69314718f;
    float p = 1.0f + f * (1.0f + f * (0.5f + f * (1.0f / 6.0f + f * (1.0f / 24.0f +
              f * (1.0f / 120.0f + f * (1.0f / 720.0f + f / 5040.0f))))));
    while (n > 0) { p *= 2.0f; n--; }
    while (n < 0) { p *= 0.5f; n++; }
    return p;
}
static float m_exp(float x) { return m_exp2(x * 1.44269504f); }
static float m_tan(float x)                      /* 0 <= x < 1.5 */
{
    float x2 = x * x, s = x, c = 1.0f, ts = x, tc = 1.0f;
    for (int k = 1; k < 10; k++) {
        ts *= -x2 / (float)((2 * k) * (2 * k + 1)); s += ts;
        tc *= -x2 / (float)((2 * k - 1) * (2 * k)); c += tc;
    }
    return s / c;
}

RT8_AUDIO_CODE static uint32_t rng_next(rt8_engine *e)
{
    uint32_t x = e->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return e->rng = x;
}

RT8_AUDIO_CODE static float norm(uint8_t v) { return (float)v * (1.0f / 127.0f); }

/* Saturación suave cúbica (sin divisiones): lineal cerca de 0, techo en ±1. */
RT8_AUDIO_CODE static float soft_clip(float x)
{
    if (x >= 1.0f) return 1.0f;
    if (x <= -1.0f) return -1.0f;
    return 1.5f * x - 0.5f * x * x * x;
}

/* a % b sin división (b > 0). */
RT8_AUDIO_CODE static uint32_t umod(uint32_t a, uint32_t b)
{
    uint32_t r = 0;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((a >> i) & 1u);
        if (r >= b) r -= b;
    }
    return r;
}

/* 1/x para x >= 1 sin división: estimación por bits + 3 pasos de Newton. */
RT8_AUDIO_CODE static float recip(float x)
{
    union { float f; int32_t i; } u = { x };
    u.i = 0x7EF311C7 - u.i;
    float y = u.f;
    y = y * (2.0f - x * y);
    y = y * (2.0f - x * y);
    y = y * (2.0f - x * y);
    return y;
}

/* ---------- inicialización ---------- */

static void default_track(rt8_track *tr, int t)
{
    memset(tr, 0, sizeof *tr);
    memcpy(tr->params, rt8_default_params, RT8_P_COUNT);
    tr->params[RT8_P_SAMPLE] = (uint8_t)t;
    tr->length = 16;
    tr->speed = 4;
}

void rt8_init(rt8_engine *e, uint32_t sample_rate)
{
    memset(e, 0, sizeof *e);
    e->sr = sample_rate;
    e->rng = 0x1234567u;
    e->pat.tempo_x10 = 1200;
    e->pat.swing = 50;
    for (int t = 0; t < RT8_TRACKS; t++) default_track(&e->pat.tracks[t], t);

    /* Tablas (aquí sí se puede usar matemática "cara"). */
    for (int i = 0; i < 49; i++)
        e->tab_pitch[i] = m_exp2((float)(i - 24) / 12.0f);
    for (int v = 0; v < 128; v++) {
        float n = (float)v / 127.0f;
        float fc = 20.0f * m_exp2(n * 9.96578428f);   /* 20 Hz .. 20 kHz */
        float fmax = 0.45f * (float)sample_rate;
        if (fc > fmax) fc = fmax;
        e->tab_cut[v] = m_tan(3.14159265f * fc / (float)sample_rate);
        float att_s = 0.0005f + n * n * n * 2.0f;
        e->tab_att[v] = 1.0f / (att_s * (float)sample_rate);
        float dec_s = 0.01f + n * n * n * 4.0f;     /* hasta -60 dB */
        e->tab_dec[v] = m_exp(-6.90775528f / (dec_s * (float)sample_rate));
        e->tab_gate[v] = v >= 127 ? 1e30f : 0.125f * m_exp2(n * 7.0f); /* 1/8..16 pasos */
    }
    for (int i = 0; i < 256; i++) e->tab_ulaw[i] = ulaw_decode((uint8_t)i);
    for (int v = 0; v < 128; v++) {
        float d = 1.0f + norm((uint8_t)v) * 8.0f;     /* misma curva que la voz */
        e->tab_drive[v] = 1.0f / soft_clip(d * 0.5f);
    }
    static const float speed_mult[RT8_SPEEDS] = {8.0f, 4.0f, 2.0f, 4.0f / 3.0f, 1.0f, 2.0f / 3.0f, 0.5f};
    for (int i = 0; i < RT8_SPEEDS; i++) e->tab_speed[i] = speed_mult[i];
    e->inv_sr = 1.0f / (float)sample_rate;
    rt8_update_timing(e);
}

/* µ-law (G.711): 8 bits por muestra con rango dinámico de unos 14 bits. */
static int16_t ulaw_decode(uint8_t u)
{
    u = (uint8_t)~u;
    int t = ((u & 0x0F) << 3) + 0x84;
    t <<= (u & 0x70) >> 4;
    return (int16_t)((u & 0x80) ? (0x84 - t) : (t - 0x84));
}

uint8_t rt8_ulaw_encode(int16_t pcm)
{
    int s = pcm, sign = 0;
    if (s < 0) { s = -s; sign = 0x80; }
    if (s > 32635) s = 32635;
    s += 0x84;
    int exp = 7;
    for (int mask = 0x4000; !(s & mask) && exp > 0; mask >>= 1) exp--;
    int mant = (s >> (exp + 3)) & 0x0F;
    return (uint8_t)~(sign | (exp << 4) | mant);
}

void rt8_set_sample_ulaw(rt8_engine *e, int slot, const uint8_t *data,
                         uint32_t len, uint32_t sample_rate)
{
    if (slot < 0 || slot >= RT8_SLOTS) return;
    e->slots[slot].data = 0;
    e->slots[slot].ulaw = data;
    e->slots[slot].len = len;
    e->slots[slot].sample_rate = sample_rate ? sample_rate : e->sr;
}

void rt8_set_sample(rt8_engine *e, int slot, const int16_t *data,
                    uint32_t len, uint32_t sample_rate)
{
    if (slot < 0 || slot >= RT8_SLOTS) return;
    e->slots[slot].ulaw = 0;
    e->slots[slot].data = data;
    e->slots[slot].len = len;
    e->slots[slot].sample_rate = sample_rate ? sample_rate : e->sr;
}

void rt8_update_timing(rt8_engine *e)
{
    float bpm = (float)e->pat.tempo_x10 / 10.0f;
    if (bpm < 30.0f) bpm = 30.0f;
    float base = (float)e->sr * 15.0f / bpm;          /* semicorchea */
    float sw = (float)e->pat.swing / 100.0f;
    if (sw < 0.5f) sw = 0.5f;
    if (sw > 0.75f) sw = 0.75f;
    e->step_even = base * 2.0f * sw;
    e->step_odd = base * 2.0f * (1.0f - sw);
}

void rt8_play(rt8_engine *e)
{
    rt8_update_timing(e);
    for (int t = 0; t < RT8_TRACKS; t++) {
        rt8_seq *s = &e->seq[t];
        s->clock = 0.0f;
        s->loop = 0;
        s->step = 0;
        s->step_shown = 0;
        s->last_cond = 0;
    }
    e->playing = 1;
}

void rt8_stop(rt8_engine *e) { e->playing = 0; }
void rt8_set_fill(rt8_engine *e, int on) { e->fill = on ? 1 : 0; }

static uint8_t clamp8(int v, int lo, int hi) { return (uint8_t)(v < lo ? lo : v > hi ? hi : v); }

void rt8_sanitize(rt8_pattern *p)
{
    p->tempo_x10 = (uint16_t)(p->tempo_x10 < 300 ? 300 : p->tempo_x10 > 3000 ? 3000 : p->tempo_x10);
    p->swing = clamp8(p->swing, 50, 75);
    for (int t = 0; t < RT8_TRACKS; t++) {
        rt8_track *tr = &p->tracks[t];
        for (int i = 0; i < RT8_P_COUNT; i++) tr->params[i] = clamp8(tr->params[i], 0, rt8_param_max[i]);
        tr->length = clamp8(tr->length, 1, RT8_MAX_STEPS);
        tr->speed = clamp8(tr->speed, 0, RT8_SPEEDS - 1);
        tr->mute = tr->mute ? 1 : 0;
        tr->solo = tr->solo ? 1 : 0;
        for (int s = 0; s < RT8_MAX_STEPS; s++) {
            rt8_step *st = &tr->steps[s];
            st->on = st->on ? 1 : 0;
            if (st->cond >= RT8_C_COUNT) st->cond = RT8_C_NONE;
            if (st->nlocks > RT8_MAX_LOCKS) st->nlocks = RT8_MAX_LOCKS;
            for (int i = 0; i < st->nlocks; i++) {
                if (st->lock_param[i] >= RT8_P_COUNT) { st->nlocks = (uint8_t)i; break; }
                st->lock_val[i] = clamp8(st->lock_val[i], 0, rt8_param_max[st->lock_param[i]]);
            }
        }
    }
}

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
    v = clamp8(v, 0, rt8_param_max[p]);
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

RT8_AUDIO_CODE static void filter_coeffs(const rt8_engine *e, rt8_voice *v, int idx)
{
    if (idx < 0) idx = 0;
    if (idx > 127) idx = 127;
    float g = e->tab_cut[idx];
    v->a1 = recip(1.0f + g * (g + v->k));
    v->a2 = g * v->a1;
    v->a3 = g * v->a2;
}

RT8_AUDIO_CODE static void voice_start(rt8_engine *e, rt8_voice *v, const uint8_t *p, float step_len)
{
    int slot = p[RT8_P_SAMPLE] & (RT8_SLOTS - 1);
    const rt8_sample *smp = &e->slots[slot];
    if ((!smp->data && !smp->ulaw) || smp->len < 2) { v->active = 0; return; }

    for (int i = 0; i < RT8_P_COUNT; i++) v->p[i] = p[i];
    v->data = smp->data;
    v->ulaw = smp->ulaw;

    /* Afinación: ±24 semitonos, y corrección si el sample tiene otra
       frecuencia de muestreo distinta a la de salida. */
    int semis = (int)p[RT8_P_TUNE] - 64;
    if (semis > 24) semis = 24;
    if (semis < -24) semis = -24;
    v->inc = e->tab_pitch[semis + 24] * (float)(int32_t)smp->sample_rate * e->inv_sr;

    float len = (float)(int32_t)(smp->len - 1);
    v->pos = len * (float)p[RT8_P_START] * (1.0f / 128.0f);
    float rest = len - v->pos;
    v->end = v->pos + (p[RT8_P_LENGTH] >= 127 ? rest : rest * norm(p[RT8_P_LENGTH]));
    if (v->end <= v->pos + 1.0f) v->end = v->pos + 1.0f;

    /* Envolvente ADSR de volumen. */
    v->env_att = e->tab_att[p[RT8_P_ATTACK] & 127];
    v->env_dec = e->tab_dec[p[RT8_P_DECAY] & 127];
    v->env_sus = norm(p[RT8_P_SUSTAIN]);
    v->env_rel = e->tab_dec[p[RT8_P_RELEASE] & 127];
    v->gate = e->tab_gate[p[RT8_P_GATE] & 127] * step_len;
    v->env = (p[RT8_P_ATTACK] == 0) ? 1.0f : 0.0f;
    v->env_stage = (p[RT8_P_ATTACK] == 0) ? 1 : 0;

    /* Envolvente AD del filtro. */
    v->fenv_att = e->tab_att[p[RT8_P_FATTACK] & 127];
    v->fenv_dec = e->tab_dec[p[RT8_P_FDECAY] & 127];
    v->fenv_amt = (float)((int)p[RT8_P_FENV] - 64);
    v->fenv = (p[RT8_P_FATTACK] == 0) ? 1.0f : 0.0f;
    v->fenv_stage = (p[RT8_P_FATTACK] == 0) ? 1 : 0;

    /* Filtro de variable de estado (tipo "TPT"): estable incluso con
       cambios bruscos, que es lo que hacen los p-locks. */
    v->ftype = p[RT8_P_FTYPE];
    v->k = 2.0f - 1.95f * norm(p[RT8_P_RESO]);
    filter_coeffs(e, v, (int)p[RT8_P_CUTOFF] + (int)(v->fenv_amt * v->fenv));
    v->ic1 = v->ic2 = 0.0f;
    v->ctl = 0;

    float l = norm(p[RT8_P_LEVEL]);
    v->gain = l * l;
    v->drive = 1.0f + norm(p[RT8_P_DRIVE]) * 8.0f;
    v->drive_gain = e->tab_drive[p[RT8_P_DRIVE] & 127];
    v->active = 1;
}

RT8_AUDIO_CODE static float voice_tick(const rt8_engine *e, rt8_voice *v)
{
    if (!v->active) return 0.0f;

    int32_t i = (int32_t)v->pos;
    float frac = v->pos - (float)i;
    int last = !(v->pos + 1.0f < v->end);
    float s0, s1;
    if (v->ulaw) {
        s0 = e->tab_ulaw[v->ulaw[i]];
        s1 = last ? s0 : e->tab_ulaw[v->ulaw[i + 1]];
    } else {
        s0 = v->data[i];
        s1 = last ? s0 : v->data[i + 1];
    }
    float x = (s0 + (s1 - s0) * frac) * (1.0f / 32768.0f);

    v->pos += v->inc;
    if (v->pos >= v->end) v->active = 0;

    /* envolvente de filtro, a ritmo de control (cada 16 muestras) */
    if (v->fenv_amt != 0.0f && (++v->ctl & 15) == 0) {
        if (v->fenv_stage == 0) {
            v->fenv += v->fenv_att * 16.0f;
            if (v->fenv >= 1.0f) { v->fenv = 1.0f; v->fenv_stage = 1; }
        } else {
            float d = v->fenv_dec;      /* d^16 con 4 multiplicaciones */
            d *= d; d *= d; d *= d; d *= d;
            v->fenv *= d;
        }
        filter_coeffs(e, v, (int)v->p[RT8_P_CUTOFF] + (int)(v->fenv_amt * v->fenv));
    }

    /* filtro */
    float v3 = x - v->ic2;
    float v1 = v->a1 * v->ic1 + v->a2 * v3;
    float v2 = v->ic2 + v->a2 * v->ic1 + v->a3 * v3;
    v->ic1 = 2.0f * v1 - v->ic1;
    v->ic2 = 2.0f * v2 - v->ic2;
    float y = v->ftype == 0 ? v2 : v->ftype == 1 ? v1 : x - v->k * v1 - v2;

    /* saturación */
    if (v->drive > 1.0f)
        y = soft_clip(y * v->drive * 0.5f) * v->drive_gain;

    /* envolvente ADSR */
    if (v->env_stage < 3) {
        v->gate -= 1.0f;
        if (v->gate <= 0.0f) v->env_stage = 3;
    }
    switch (v->env_stage) {
    case 0:
        v->env += v->env_att;
        if (v->env >= 1.0f) { v->env = 1.0f; v->env_stage = 1; }
        break;
    case 1:
        v->env = v->env_sus + (v->env - v->env_sus) * v->env_dec;
        if (v->env - v->env_sus < 0.0005f) { v->env = v->env_sus; v->env_stage = 2; }
        break;
    case 2:
        v->env = v->env_sus;
        break;
    default:
        v->env *= v->env_rel;
        break;
    }
    if (v->env_stage >= 1 && v->env < 0.0001f) v->active = 0;
    return y * v->env * v->gain;
}

RT8_AUDIO_CODE static float track_step_len(const rt8_engine *e, int t)
{
    return e->step_even * e->tab_speed[e->pat.tracks[t].speed < RT8_SPEEDS ? e->pat.tracks[t].speed : 4];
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
    voice_start(e, &e->voice[t], p, track_step_len(e, t));
}

/* ---------- secuenciador ---------- */

RT8_AUDIO_CODE static int eval_cond(rt8_engine *e, rt8_seq *s, const rt8_step *st)
{
    int r;
    switch (st->cond) {
    case RT8_C_NONE:      return 1;
    case RT8_C_PRE:       return s->last_cond;
    case RT8_C_NOT_PRE:   return !s->last_cond;
    case RT8_C_PROB: {
        int pct = st->cond_a ? st->cond_a : 50;
        r = (int)(((rng_next(e) >> 16) * 100u) >> 16) < pct;
        break;
    }
    case RT8_C_RATIO: {
        int b = st->cond_b ? st->cond_b : 1;
        int a = st->cond_a ? st->cond_a : 1;
        if (a > b) a = b;
        r = (int)umod(s->loop, (uint32_t)b) == a - 1;
        break;
    }
    case RT8_C_FILL:      r = e->fill; break;
    case RT8_C_NOT_FILL:  r = !e->fill; break;
    case RT8_C_FIRST:     r = s->loop == 0; break;
    case RT8_C_NOT_FIRST: r = s->loop != 0; break;
    default:              return 1;
    }
    s->last_cond = (uint8_t)r;
    return r;
}

/* Cada pista avanza con su propio reloj: longitud y velocidad propias. */
RT8_AUDIO_CODE static void run_step(rt8_engine *e, int t)
{
    const rt8_track *tr = &e->pat.tracks[t];
    rt8_seq *s = &e->seq[t];
    int step = s->step;
    int len = tr->length;
    if (len < 1 || len > RT8_MAX_STEPS) len = 16;
    if (step >= len) step = 0;
    s->step_shown = (uint8_t)step;

    const rt8_step *st = &tr->steps[step];
    if (st->on && eval_cond(e, s, st) && !tr->mute && (!e->solo_any || tr->solo))
        rt8_trigger(e, t, st);

    float mult = e->tab_speed[tr->speed < RT8_SPEEDS ? tr->speed : 4];
    s->clock += ((step & 1) ? e->step_odd : e->step_even) * mult;
    if (++step >= len) { step = 0; s->loop++; }
    s->step = (uint8_t)step;
}

RT8_AUDIO_CODE static float render_one(rt8_engine *e)
{
    if (e->playing) {
        for (int t = 0; t < RT8_TRACKS; t++) {
            e->seq[t].clock -= 1.0f;
            while (e->seq[t].clock <= 0.0f) run_step(e, t);
        }
    }
    float mix = 0.0f;
    for (int t = 0; t < RT8_TRACKS; t++) mix += voice_tick(e, &e->voice[t]);
    return soft_clip(mix * 0.47f);                 /* -1..1, ganancia ~0.7 */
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
