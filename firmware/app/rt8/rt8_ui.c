/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 *
 * RITMO-8 — interfaz en el FM-1 (sustituye a app/screen.c del firmware oficial).
 * La fuente de 5x7 procede de app/screen.c de FM1 Open (GPL-3.0 con la misma
 * excepción de enlace). La forma de repartir los controles (páginas por botón,
 * capas al mantener, 4 diales en pantalla) sigue la idea de Felucca y SLOOP.
 *
 * Ruedas fijas
 *   ALGORITHM ....... pista            PRESETS ....... sample de la pista
 *   SELECT .......... tempo            KNOB 1-4 ...... los 4 diales de la página
 * Páginas (pulsar: abre; volver a pulsar: siguiente página)
 *   HOME  PRINCIPAL (TUNE CUT DEC LVL) · RELOJ (BPM SWING PASOS VEL)
 *   EDIT  SAMPLE (SMP STRT LEN TUNE)   · PISTA (PASOS VEL DRV LVL)
 *   ENV   VOLUMEN (ATK DEC SUS REL)    · FILTRO ENV (FENV FATK FDEC GATE)
 *   FX    FILTRO (FTYP CUT RES DRV)
 *   GLO   MEZCLA 1-4 · MEZCLA 5-8 (niveles de pista)
 * Pasos (modo PASOS)
 *   tecla blanca .............. poner / quitar paso de la página visible
 *   mantener paso + KNOB 1-4 .. parameter lock de la página abierta
 *   mantener paso + SELECT/OCT  condición del paso
 *   mantener paso + EDIT ...... borrar locks y condición
 *   OCT- / OCT+ ............... página de pasos anterior / siguiente
 *   teclas negras 1-8 ......... elegir pista y oírla
 * Modo TECLADO (SEQ cambia de modo)
 *   las 27 teclas tocan la pista elegida; OCT- / OCT+ = octava
 *   REC armado + PLAY ......... grabación en vivo, cuantizada al paso
 * Capa GLO (mantener)
 *   blancas 1-8 silencio · 9-15 solo · 16 FILL
 * PLAY play/stop · REC armar grabación · SAVE guardar (se guarda solo al parar)
 */
#include "instrument.h"
#include "fm1.h"
#include "fm1_device.h"
#include "rt8_engine.h"
#include "rt8_kit.h"
#include <string.h>

#define SR 44118U   /* frecuencia real del DAC del FM-1 (FM1_AUDIO_HARDWARE_RATE) */

enum { OCT_DOWN, OCT_UP, FX, SCL, ENV, LFO, EDIT, GLO, HOME, SAVE, ARP, SEQ, PLAY, REC };
#define BUTTON(b) (1U << (b))

/* Teclas: 27 notas (F3..G5). Las 16 blancas son los pasos. */
static const uint8_t white_keys[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
static const uint8_t black_keys[8] = {1, 3, 5, 8, 10, 13, 15, 17};
enum { KEY_LOWEST_NOTE = 53 };      /* F3 */

/* Colores RGB565 */
enum { BG = 0x0000, PANEL = 0x18e3, TEXT = 0xef5d, DIM = 0x738e, ACCENT = 0x07ff,
       AMBER = 0xfd20, GREEN = 0x07e0, RED = 0xf800, WHITE = 0xffff };
static const uint16_t track_color[8] = {0xfba5, 0xff06, 0x07bf, 0x3c9f, 0x4eae, 0xac9f, 0xed18, 0x06d4};

/* Ruedas físicas del FM-1 (índice en fm1_controls.encoders) */
enum { ENC_SELECT = 0, ENC_ALGO = 1, ENC_K1 = 2, ENC_K2 = 3, ENC_K3 = 4, ENC_K4 = 5, ENC_PRESETS = 6 };

/* Parámetros "de pista" que no son del sonido */
enum { X_BPM = 100, X_SWING, X_STEPS, X_SPEED, X_MIX = 110 /* + pista */ };

struct page { const char *name; uint8_t p[4]; };
static const struct page pages[] = {
    {"PRINCIPAL",  {RT8_P_TUNE, RT8_P_CUTOFF, RT8_P_DECAY, RT8_P_LEVEL}},
    {"RELOJ",      {X_BPM, X_SWING, X_STEPS, X_SPEED}},
    {"SAMPLE",     {RT8_P_SAMPLE, RT8_P_START, RT8_P_LENGTH, RT8_P_TUNE}},
    {"PISTA",      {X_STEPS, X_SPEED, RT8_P_DRIVE, RT8_P_LEVEL}},
    {"ENV VOLUMEN", {RT8_P_ATTACK, RT8_P_DECAY, RT8_P_SUSTAIN, RT8_P_RELEASE}},
    {"ENV FILTRO", {RT8_P_FENV, RT8_P_FATTACK, RT8_P_FDECAY, RT8_P_GATE}},
    {"FILTRO",     {RT8_P_FTYPE, RT8_P_CUTOFF, RT8_P_RESO, RT8_P_DRIVE}},
    {"MEZCLA 1-4", {X_MIX + 0, X_MIX + 1, X_MIX + 2, X_MIX + 3}},
    {"MEZCLA 5-8", {X_MIX + 4, X_MIX + 5, X_MIX + 6, X_MIX + 7}},
};
static const struct { uint8_t button, first, count; } groups[] = {
    {HOME, 0, 2}, {EDIT, 2, 2}, {ENV, 4, 2}, {FX, 6, 1}, {GLO, 7, 2}};
#define N_GROUPS (sizeof groups / sizeof groups[0])

/* Condiciones que se recorren con SELECT / OCT manteniendo un paso */
static const uint8_t cond_presets[][3] = {
    {RT8_C_NONE, 0, 0}, {RT8_C_PROB, 50, 0}, {RT8_C_PROB, 25, 0}, {RT8_C_PROB, 75, 0},
    {RT8_C_RATIO, 1, 2}, {RT8_C_RATIO, 2, 2}, {RT8_C_RATIO, 1, 4}, {RT8_C_RATIO, 4, 4},
    {RT8_C_FILL, 0, 0}, {RT8_C_NOT_FILL, 0, 0}, {RT8_C_FIRST, 0, 0}, {RT8_C_NOT_FIRST, 0, 0},
    {RT8_C_PRE, 0, 0}, {RT8_C_NOT_PRE, 0, 0},
};
#define N_COND (sizeof cond_presets / sizeof cond_presets[0])

static rt8_engine eng;
static volatile uint8_t engine_ready;

static unsigned track, page_now, step_page, held_step = 255, held_used, touched_dial = 255;
static unsigned keys_mode, rec_armed, glo_down, glo_used;
static int octave;
static uint32_t prev_keys, prev_buttons, frame_ms, led_cache[2];
static unsigned dirty, shown_playing = 2;
static uint8_t shown_steps[RT8_TRACKS];
static const char *notice;
static uint32_t notice_until;

static void show_notice(const char *msg, uint32_t ms)
{
    notice = msg;
    notice_until = fm1_millis() + ms;
}

/* ---------- guardado en la flash ----------
 * La zona de usuario la comparte el firmware oficial. RITMO-8 usa los huecos
 * de proyecto 10-11 y 12-13 (dos copias alternas de 8 KiB). Se escriben los
 * datos y, al final, la cabecera: si se corta la luz a medias, esa copia no
 * vale y se carga la otra. */
enum { SAVE_COPY0 = 10 * 4096, SAVE_COPY1 = 12 * 4096, SAVE_BYTES = 2 * 4096,
       SAVE_MAGIC = 0x53385452u /* "RT8S" */, SAVE_VERSION = 3, SAVE_HEADER = 32 };
struct save_header { uint32_t magic, version, size, seq, crc, reserved[3]; };
_Static_assert(sizeof(struct save_header) == SAVE_HEADER, "cabecera");
_Static_assert(SAVE_HEADER + sizeof(rt8_pattern) <= SAVE_BYTES, "el patrón cabe en 8 KiB");

static uint32_t save_seq, last_edit_ms;
static unsigned save_copy, save_pending;

static uint32_t crc32_buf(uint32_t crc, const uint8_t *p, unsigned n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static int load_copy(unsigned copy, uint32_t *seq)
{
    struct save_header h;
    uint32_t base = copy ? SAVE_COPY1 : SAVE_COPY0;
    if (fm1_flash_read(base, &h, sizeof h)) return -1;
    if (h.magic != SAVE_MAGIC || h.version != SAVE_VERSION || h.size != sizeof(rt8_pattern)) return -1;
    if (fm1_flash_read(base + SAVE_HEADER, &eng.pat, sizeof eng.pat)) return -1;
    if (crc32_buf(0, (const uint8_t *)&eng.pat, sizeof eng.pat) != h.crc) return -1;
    *seq = h.seq;
    return 0;
}

static int load_pattern(void)
{
    if (fm1_flash_size() < SAVE_COPY1 + SAVE_BYTES) return -1;
    struct save_header h0, h1;
    int v0 = !fm1_flash_read(SAVE_COPY0, &h0, sizeof h0) && h0.magic == SAVE_MAGIC;
    int v1 = !fm1_flash_read(SAVE_COPY1, &h1, sizeof h1) && h1.magic == SAVE_MAGIC;
    unsigned first = (v1 && (!v0 || (int32_t)(h1.seq - h0.seq) > 0)) ? 1 : 0;
    for (unsigned k = 0; k < 2; ++k) {
        unsigned copy = k ? !first : first;
        uint32_t seq;
        if (!load_copy(copy, &seq)) {
            rt8_sanitize(&eng.pat);
            save_seq = seq;
            save_copy = copy;
            return 0;
        }
    }
    return -1;
}

static int save_pattern(void)
{
    if (fm1_flash_size() < SAVE_COPY1 + SAVE_BYTES) return -1;
    unsigned copy = !save_copy;                         /* la otra copia */
    uint32_t base = copy ? SAVE_COPY1 : SAVE_COPY0;
    struct save_header h = {SAVE_MAGIC, SAVE_VERSION, sizeof(rt8_pattern), save_seq + 1,
                            crc32_buf(0, (const uint8_t *)&eng.pat, sizeof eng.pat), {0, 0, 0}};
    int r = fm1_flash_erase(base);
    if (!r) r = fm1_flash_erase(base + 4096);
    if (!r) r = fm1_flash_write(base + SAVE_HEADER, &eng.pat, sizeof eng.pat);
    if (!r) r = fm1_flash_write(base, &h, sizeof h);    /* la cabecera, lo último */
    if (r) return r;
    save_seq = h.seq;
    save_copy = copy;
    return 0;
}

/* ---------- audio (lo llama la interrupción de audio, app/board/audio.c) ---------- */

FM1_AUDIO_CODE void rt8_fw_render(int32_t *output)
{
    if (engine_ready) rt8_render_q23(&eng, output, FM1_BLOCK_FRAMES);
}

/* Cambios en el motor: se hacen con las interrupciones paradas un instante,
   para que el audio nunca vea un estado a medias. */
#define ENGINE_EDIT(code) do { uint32_t f_ = fm1_device_irq_save(); code; fm1_device_irq_restore(f_); } while (0)

/* ---------- dibujo por franjas de 16 filas ---------- */

enum { BAND = 16 };
static uint16_t band[FM1_SCREEN_WIDTH * BAND];
static unsigned band_top;

static void fill(int x, int y, int w, int h, uint16_t c)
{
    int y0 = y < (int)band_top ? (int)band_top : y;
    int y1 = y + h > (int)(band_top + BAND) ? (int)(band_top + BAND) : y + h;
    int x0 = x < 0 ? 0 : x, x1 = x + w > (int)FM1_SCREEN_WIDTH ? (int)FM1_SCREEN_WIDTH : x + w;
    for (int r = y0; r < y1; ++r)
        for (int q = x0; q < x1; ++q) band[(r - band_top) * FM1_SCREEN_WIDTH + q] = c;
}

static const uint8_t font[36][5] = {
    {0x3e, 0x51, 0x49, 0x45, 0x3e}, {0, 0x42, 0x7f, 0x40, 0},       {0x42, 0x61, 0x51, 0x49, 0x46},
    {0x21, 0x41, 0x45, 0x4b, 0x31}, {0x18, 0x14, 0x12, 0x7f, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
    {0x3c, 0x4a, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03}, {0x36, 0x49, 0x49, 0x49, 0x36},
    {0x06, 0x49, 0x49, 0x29, 0x1e}, {0x7e, 0x11, 0x11, 0x11, 0x7e}, {0x7f, 0x49, 0x49, 0x49, 0x36},
    {0x3e, 0x41, 0x41, 0x41, 0x22}, {0x7f, 0x41, 0x41, 0x22, 0x1c}, {0x7f, 0x49, 0x49, 0x49, 0x41},
    {0x7f, 0x09, 0x09, 0x09, 0x01}, {0x3e, 0x41, 0x49, 0x49, 0x7a}, {0x7f, 0x08, 0x08, 0x08, 0x7f},
    {0, 0x41, 0x7f, 0x41, 0},       {0x20, 0x40, 0x41, 0x3f, 0x01}, {0x7f, 0x08, 0x14, 0x22, 0x41},
    {0x7f, 0x40, 0x40, 0x40, 0x40}, {0x7f, 0x02, 0x0c, 0x02, 0x7f}, {0x7f, 0x04, 0x08, 0x10, 0x7f},
    {0x3e, 0x41, 0x41, 0x41, 0x3e}, {0x7f, 0x09, 0x09, 0x09, 0x06}, {0x3e, 0x41, 0x51, 0x21, 0x5e},
    {0x7f, 0x09, 0x19, 0x29, 0x46}, {0x46, 0x49, 0x49, 0x49, 0x31}, {0x01, 0x01, 0x7f, 0x01, 0x01},
    {0x3f, 0x40, 0x40, 0x40, 0x3f}, {0x1f, 0x20, 0x40, 0x20, 0x1f}, {0x3f, 0x40, 0x38, 0x40, 0x3f},
    {0x63, 0x14, 0x08, 0x14, 0x63}, {0x07, 0x08, 0x70, 0x08, 0x07}, {0x61, 0x51, 0x49, 0x45, 0x43}};

static const uint8_t *glyph(char c, uint8_t tmp[5])
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c >= '0' && c <= '9') return font[c - '0'];
    if (c >= 'A' && c <= 'Z') return font[10 + c - 'A'];
    memset(tmp, 0, 5);
    switch (c) {
    case '-': memset(tmp, 8, 5); break;
    case '+': memset(tmp, 8, 5); tmp[2] = 0x3e; break;
    case '.': tmp[1] = tmp[2] = 0x60; break;
    case ':': tmp[2] = 0x36; break;
    case '%': tmp[0] = 0x63; tmp[1] = 0x13; tmp[2] = 8; tmp[3] = 0x64; tmp[4] = 0x63; break;
    case '!': tmp[2] = 0x5f; break;
    case '/': tmp[0] = 0x60; tmp[1] = 0x18; tmp[2] = 0x06; tmp[3] = 1; break;
    case '_': memset(tmp, 0x40, 5); break;
    default: break;
    }
    return tmp;
}

static void text(int x, int y, const char *s, unsigned scale, uint16_t c)
{
    if (y + 7 * (int)scale <= (int)band_top || y >= (int)(band_top + BAND)) return;
    for (; *s && x < (int)FM1_SCREEN_WIDTH; ++s, x += 6 * (int)scale) {
        uint8_t tmp[5];
        const uint8_t *g = glyph(*s, tmp);
        for (unsigned col = 0; col < 5; ++col)
            for (unsigned row = 0; row < 7; ++row)
                if (g[col] & (1U << row))
                    fill(x + (int)(col * scale), y + (int)(row * scale), (int)scale, (int)scale, c);
    }
}

static void number(char *out, int v)
{
    char tmp[12];
    unsigned n = 0, neg = v < 0;
    unsigned u = neg ? (unsigned)-v : (unsigned)v;
    do { tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) *out++ = '-';
    while (n) *out++ = tmp[--n];
    *out = 0;
}

/* ---------- valores de los diales ---------- */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }


static unsigned step_value(unsigned t, unsigned s, unsigned p, unsigned *locked)
{
    const rt8_step *st = &eng.pat.tracks[t].steps[s];
    for (unsigned i = 0; i < st->nlocks; ++i)
        if (st->lock_param[i] == p) { *locked = 1; return st->lock_val[i]; }
    *locked = 0;
    return eng.pat.tracks[t].params[p];
}

/* Valor actual, máximo y si está bloqueado en el paso mantenido. */
static int dial_value(unsigned code, int *max, unsigned *locked)
{
    const rt8_track *tr = &eng.pat.tracks[track];
    *locked = 0;
    if (code < RT8_P_COUNT) {
        *max = code == RT8_P_SAMPLE ? RT8_KIT_SIZE - 1 : rt8_param_max[code];
        return held_step < RT8_MAX_STEPS ? (int)step_value(track, held_step, code, locked) : tr->params[code];
    }
    switch (code) {
    case X_BPM:   *max = 300; return eng.pat.tempo_x10 / 10;
    case X_SWING: *max = 75; return eng.pat.swing;
    case X_STEPS: *max = RT8_MAX_STEPS; return tr->length;
    case X_SPEED: *max = RT8_SPEEDS - 1; return tr->speed;
    default:
        *max = 127;
        return eng.pat.tracks[(code - X_MIX) & 7].params[RT8_P_LEVEL];
    }
}

static const char *dial_label(unsigned code, char *buf)
{
    if (code < RT8_P_COUNT) return rt8_param_names[code];
    switch (code) {
    case X_BPM: return "BPM";
    case X_SWING: return "SWG";
    case X_STEPS: return "PASOS";
    case X_SPEED: return "VEL";
    default: strcpy(buf, "PISTA"); buf[5] = (char)('1' + ((code - X_MIX) & 7)); buf[6] = 0; return buf;
    }
}

static void value_text(unsigned code, int v, char *out)
{
    if (code == RT8_P_SAMPLE) {
        strcpy(out, rt8_kit[v % RT8_KIT_SIZE].name);
    } else if (code == RT8_P_TUNE || code == RT8_P_FENV) {
        int st = v - 64;
        if (code == RT8_P_TUNE) st = clampi(st, -24, 24);
        if (st > 0) { out[0] = '+'; number(out + 1, st); } else number(out, st);
    } else if (code == RT8_P_FTYPE) {
        strcpy(out, v == 0 ? "LP" : v == 1 ? "BP" : "HP");
    } else if (code == RT8_P_GATE && v >= 127) {
        strcpy(out, "INF");
    } else if (code == X_SPEED) {
        out[0] = 'X'; strcpy(out + 1, rt8_speed_names[v % RT8_SPEEDS]);
    } else if (code == X_SWING) {
        number(out, v); strcat(out, "%");
    } else number(out, v);
}

/* Cambia un dial. Con un paso mantenido, los parámetros de sonido se
   bloquean en ese paso (p-lock); los de pista no admiten lock. */
static void edit_dial(unsigned code, int d)
{
    rt8_track *tr = &eng.pat.tracks[track];
    if (code < RT8_P_COUNT) {
        int max = code == RT8_P_SAMPLE ? RT8_KIT_SIZE - 1 : rt8_param_max[code];
        if (held_step < RT8_MAX_STEPS) {
            unsigned locked;
            int v = clampi((int)step_value(track, held_step, code, &locked) + d, 0, max);
            ENGINE_EDIT(rt8_set_trig(&eng, (int)track, (int)held_step, 1);
                        rt8_set_lock(&eng, (int)track, (int)held_step, (rt8_param)code, v));
            held_used = 1;
        } else {
            tr->params[code] = (uint8_t)clampi((int)tr->params[code] + d, 0, max);
        }
        return;
    }
    switch (code) {
    case X_BPM:
        eng.pat.tempo_x10 = (uint16_t)clampi((int)eng.pat.tempo_x10 + d * 10, 300, 3000);
        ENGINE_EDIT(rt8_update_timing(&eng));
        break;
    case X_SWING:
        eng.pat.swing = (uint8_t)clampi((int)eng.pat.swing + d, 50, 75);
        ENGINE_EDIT(rt8_update_timing(&eng));
        break;
    case X_STEPS: tr->length = (uint8_t)clampi((int)tr->length + d, 1, RT8_MAX_STEPS); break;
    case X_SPEED: tr->speed = (uint8_t)clampi((int)tr->speed + d, 0, RT8_SPEEDS - 1); break;
    default: {
        uint8_t *l = &eng.pat.tracks[(code - X_MIX) & 7].params[RT8_P_LEVEL];
        *l = (uint8_t)clampi((int)*l + d, 0, 127);
    }
    }
}

static void cond_text(const rt8_step *st, char *out)
{
    char a[6], b[6];
    switch (st->cond) {
    case RT8_C_PROB: number(out, st->cond_a); strcat(out, "%"); break;
    case RT8_C_RATIO: number(a, st->cond_a); number(b, st->cond_b); strcpy(out, a); strcat(out, ":"); strcat(out, b); break;
    default: strcpy(out, rt8_cond_names[st->cond < RT8_C_COUNT ? st->cond : 0]); break;
    }
}

static void cycle_cond(int d)
{
    rt8_step *st = &eng.pat.tracks[track].steps[held_step];
    int cur = 0;
    for (unsigned i = 0; i < N_COND; ++i)
        if (cond_presets[i][0] == st->cond && cond_presets[i][1] == st->cond_a && cond_presets[i][2] == st->cond_b)
            cur = (int)i;
    cur = (cur + d % (int)N_COND + (int)N_COND) % (int)N_COND;
    ENGINE_EDIT(rt8_set_trig(&eng, (int)track, (int)held_step, 1);
                rt8_set_cond(&eng, (int)track, (int)held_step, (rt8_cond)cond_presets[cur][0],
                             cond_presets[cur][1], cond_presets[cur][2]));
    held_used = 1;
}

static void update_solo(void)
{
    unsigned any = 0;
    for (unsigned t = 0; t < RT8_TRACKS; ++t) any |= eng.pat.tracks[t].solo;
    eng.solo_any = (uint8_t)any;
}

/* ---------- escena ---------- */

static void scene(void)
{
    char buf[24], lab[8];
    const rt8_pattern *pat = &eng.pat;
    const rt8_track *cur = &pat->tracks[track];
    unsigned base = step_page * 16;

    /* Cabecera: página, modo, tempo, transporte */
    fill(0, 0, 240, 22, PANEL);
    if (notice) {
        fill(0, 0, 240, 22, AMBER);
        text(6, 8, notice, 1, BG);
    } else {
        const char *gname = "HOME";
        for (unsigned g = 0; g < N_GROUPS; ++g)
            if (page_now >= groups[g].first && page_now < groups[g].first + groups[g].count)
                gname = groups[g].button == EDIT ? "EDIT" : groups[g].button == ENV ? "ENV" :
                        groups[g].button == FX ? "FX" : groups[g].button == GLO ? "GLO" : "HOME";
        text(4, 4, gname, 1, DIM);
        text(4, 13, pages[page_now].name, 1, ACCENT);
        if (glo_down) text(84, 8, "CAPA GLO", 1, AMBER);
        else if (keys_mode) text(84, 8, rec_armed ? "TECLADO REC" : "TECLADO", 1, rec_armed ? RED : GREEN);
        else if (rec_armed) text(84, 8, "REC", 1, RED);
        number(buf, pat->tempo_x10 / 10);
        text(168, 8, buf, 1, TEXT);
        if (eng.fill) text(150, 8, "F", 1, AMBER);
        fill(222, 6, 10, 10, eng.playing ? GREEN : DIM);
    }

    /* Rejilla: 8 pistas x 16 pasos de la página visible */
    for (unsigned t = 0; t < RT8_TRACKS; ++t) {
        int y = 26 + (int)t * 12;
        const rt8_track *tr = &pat->tracks[t];
        uint16_t c = tr->mute || (eng.solo_any && !tr->solo) ? DIM : track_color[t];
        const char *nm = rt8_kit[tr->params[RT8_P_SAMPLE] % RT8_KIT_SIZE].name;
        if (t == track) fill(0, y - 1, 30, 11, c);
        buf[0] = (char)('1' + t); buf[1] = ' '; buf[2] = nm[0]; buf[3] = nm[0] ? nm[1] : 0; buf[4] = 0;
        text(3, y + 1, buf, 1, t == track ? BG : c);
        if (tr->solo) fill(27, y, 3, 9, AMBER);
        for (unsigned s = 0; s < 16; ++s) {
            int x = 32 + (int)s * 13;
            unsigned abs = base + s;
            const rt8_step *st = &tr->steps[abs];
            uint16_t cell = abs >= tr->length ? BG : st->on ? c : PANEL;
            if (eng.playing && abs == eng.seq[t].step_shown && abs < tr->length) fill(x - 1, y - 1, 13, 11, WHITE);
            fill(x, y, 11, 9, cell);
            if (st->on && st->nlocks && abs < tr->length) fill(x + 4, y + 3, 3, 3, BG);
            if (st->on && st->cond && abs < tr->length) fill(x, y, 3, 3, AMBER);
            if (abs == held_step && t == track) fill(x + 3, y + 7, 5, 2, AMBER);
        }
    }

    /* Línea de información */
    int y = 125;
    fill(0, y - 2, 240, 1, PANEL);
    if (glo_down) {
        text(4, y + 2, "1-8 SILENCIO  9-15 SOLO  16 FILL", 1, AMBER);
    } else if (held_step < RT8_MAX_STEPS) {
        const rt8_step *st = &cur->steps[held_step];
        strcpy(buf, "PASO ");
        number(buf + 5, (int)held_step + 1);
        text(4, y + 2, buf, 1, AMBER);
        cond_text(st, lab);
        strcpy(buf, "COND ");
        strcat(buf, lab);
        text(64, y + 2, buf, 1, AMBER);
        strcpy(buf, "LOCKS ");
        number(buf + 6, st->nlocks);
        text(170, y + 2, buf, 1, DIM);
    } else {
        strcpy(buf, "PISTA ");
        number(buf + 6, (int)track + 1);
        text(4, y + 2, buf, 1, track_color[track]);
        text(56, y + 2, rt8_kit[cur->params[RT8_P_SAMPLE] % RT8_KIT_SIZE].name, 1, TEXT);
        if (keys_mode) {
            strcpy(buf, "OCT ");
            if (octave > 0) strcat(buf, "+");
            number(buf + strlen(buf), octave);
        } else {
            strcpy(buf, "PAG ");
            number(buf + 4, (int)step_page + 1);
            strcat(buf, "/");
            number(buf + strlen(buf), (cur->length + 15) / 16);
        }
        text(186, y + 2, buf, 1, DIM);
    }

    /* Los 4 diales de la página abierta (KNOB 1-4) */
    for (unsigned i = 0; i < 4; ++i) {
        unsigned code = pages[page_now].p[i];
        int x = 2 + (int)i * 60, yy = 142;
        int max;
        unsigned locked;
        int v = dial_value(code, &max, &locked);
        uint16_t c = locked ? AMBER : i == touched_dial ? ACCENT : TEXT;
        fill(x, yy, 56, 96, PANEL);
        fill(x, yy, 56, 3, code >= X_MIX ? track_color[(code - X_MIX) & 7] : c);
        buf[0] = 'K'; buf[1] = (char)('1' + i); buf[2] = 0;
        text(x + 4, yy + 8, buf, 1, DIM);
        text(x + 4, yy + 22, dial_label(code, lab), 1, c);
        value_text(code, v, buf);
        text(x + 4, yy + 40, buf, strlen(buf) <= 4 ? 2 : 1, c);
        /* barra vertical de valor */
        int h = max > 0 ? 34 * (v < 0 ? 0 : v) / max : 0;
        fill(x + 4, yy + 58, 48, 34, BG);
        fill(x + 4, yy + 92 - h, 48, h, c);
    }
}

static void redraw(void)
{
    for (band_top = 0; band_top < FM1_SCREEN_HEIGHT; band_top += BAND) {
        for (unsigned i = 0; i < FM1_SCREEN_WIDTH * BAND; ++i) band[i] = BG;
        scene();
        (void)fm1_screen_blit(0, band_top, FM1_SCREEN_WIDTH, BAND, band, FM1_SCREEN_WIDTH * BAND);
    }
}

/* ---------- LEDs ---------- */

static void leds(void)
{
    uint32_t notes = 0, buttons = 0;
    const rt8_track *tr = &eng.pat.tracks[track];
    if (glo_down) {
        for (unsigned t = 0; t < 8; ++t) {
            if (!eng.pat.tracks[t].mute) notes |= 1U << white_keys[t];
            if (t < 7 && eng.pat.tracks[t].solo) notes |= 1U << white_keys[8 + t];
        }
        if (eng.fill) notes |= 1U << white_keys[15];
    } else if (!keys_mode) {
        for (unsigned s = 0; s < 16; ++s) {
            unsigned abs = step_page * 16 + s;
            unsigned on = abs < tr->length && tr->steps[abs].on;
            if (eng.playing && abs == eng.seq[track].step_shown) on = !on;
            if (on) notes |= 1U << white_keys[s];
        }
        notes |= 1U << black_keys[track];
    }
    if (eng.playing) buttons |= BUTTON(PLAY);
    if (rec_armed) buttons |= BUTTON(REC);
    if (keys_mode) buttons |= BUTTON(SEQ);
    for (unsigned g = 0; g < N_GROUPS; ++g)
        if (page_now >= groups[g].first && page_now < groups[g].first + groups[g].count)
            buttons |= BUTTON(groups[g].button);
    if (notes != led_cache[0]) {
        for (unsigned k = 0; k < 27; ++k)
            if (((notes ^ led_cache[0]) >> k) & 1U) fm1_led_set(14 + k, (int)((notes >> k) & 1U));
        led_cache[0] = notes;
    }
    if (buttons != led_cache[1]) {
        for (unsigned b = 0; b < 14; ++b)
            if (((buttons ^ led_cache[1]) >> b) & 1U) fm1_led_set(b, (int)((buttons >> b) & 1U));
        led_cache[1] = buttons;
    }
}

/* ---------- patrón inicial ---------- */

static void demo_pattern(void)
{
    static const char *rows[8] = {
        "x...x...x...x...", "....x.......x...", "................", "x.x.x.x.x.x.x.x.",
        "..x...x...x...x.", "................", "................", "................"};
    for (unsigned t = 0; t < 8; ++t)
        for (unsigned s = 0; s < 16; ++s) eng.pat.tracks[t].steps[s].on = rows[t][s] == 'x';
    eng.pat.tracks[3].params[RT8_P_DECAY] = 40;
    eng.pat.tracks[3].params[RT8_P_SUSTAIN] = 0;
    eng.pat.tracks[4].params[RT8_P_DECAY] = 60;
    eng.pat.tracks[4].params[RT8_P_SUSTAIN] = 0;
    eng.pat.tracks[4].params[RT8_P_LEVEL] = 80;
}

/* ---------- teclado y grabación en vivo ---------- */

static void play_key(unsigned key)
{
    int note = KEY_LOWEST_NOTE + (int)key + 12 * octave;
    int tune = clampi(64 + note - 60, 40, 88);          /* C4 = afinación original */
    rt8_step tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.nlocks = 1;
    tmp.lock_param[0] = RT8_P_TUNE;
    tmp.lock_val[0] = (uint8_t)tune;
    ENGINE_EDIT(rt8_trigger(&eng, (int)track, &tmp));
    if (rec_armed && eng.playing) {
        /* Cuantiza al paso más cercano: el que acaba de sonar o el siguiente. */
        const rt8_seq *s = &eng.seq[track];
        float len = eng.step_even * eng.tab_speed[eng.pat.tracks[track].speed % RT8_SPEEDS];
        unsigned target = s->clock < len * 0.5f ? s->step : s->step_shown;
        if (target >= eng.pat.tracks[track].length) target = 0;
        ENGINE_EDIT(rt8_set_trig(&eng, (int)track, (int)target, 1);
                    rt8_set_lock(&eng, (int)track, (int)target, RT8_P_TUNE, tune));
    }
}

/* ---------- entradas ---------- */

static void open_group(unsigned button)
{
    for (unsigned g = 0; g < N_GROUPS; ++g) {
        if (groups[g].button != button) continue;
        unsigned first = groups[g].first, n = groups[g].count;
        if (page_now >= first && page_now < first + n) page_now = first + (page_now - first + 1) % n;
        else page_now = first;
        touched_dial = 255;
    }
}

static void apply(const struct fm1_controls *c)
{
    uint32_t pressed = c->buttons & ~prev_buttons, released = prev_buttons & ~c->buttons;
    uint32_t key_down = c->keys & ~prev_keys, key_up = prev_keys & ~c->keys;
    rt8_track *tr = &eng.pat.tracks[track];

    /* Capa GLO (mantener): silencios, solos y FILL. Pulsar y soltar sin
       tocar nada abre las páginas de mezcla. */
    if (pressed & BUTTON(GLO)) { glo_down = 1; glo_used = 0; }
    if (glo_down) {
        for (unsigned k = 0; k < 16; ++k) {
            if (!(key_down & (1U << white_keys[k]))) continue;
            glo_used = 1;
            if (k < 8) eng.pat.tracks[k].mute ^= 1;
            else if (k < 15) { eng.pat.tracks[k - 8].solo ^= 1; update_solo(); }
        }
        unsigned fill_on = (c->keys & (1U << white_keys[15])) != 0;
        if (fill_on != eng.fill) ENGINE_EDIT(rt8_set_fill(&eng, (int)fill_on));
        if (released & BUTTON(GLO)) {
            glo_down = 0;
            if (eng.fill) ENGINE_EDIT(rt8_set_fill(&eng, 0));
            if (!glo_used) open_group(GLO);
        }
    }

    if (pressed & BUTTON(PLAY)) {
        if (eng.playing) ENGINE_EDIT(rt8_stop(&eng));
        else ENGINE_EDIT(rt8_play(&eng));
    }
    if (pressed & BUTTON(REC)) rec_armed ^= 1;
    if (pressed & BUTTON(SEQ)) { keys_mode ^= 1; held_step = 255; }
    if (pressed & (BUTTON(LFO) | BUTTON(SCL) | BUTTON(ARP))) show_notice("PROXIMAMENTE", 900);
    if (pressed & BUTTON(SAVE)) {
        if (eng.playing) show_notice("PARA (STOP) PARA GUARDAR", 1500);
        else { show_notice(save_pattern() ? "ERROR AL GUARDAR" : "GUARDADO", 1200); save_pending = 0; }
    }

    /* Con un paso mantenido, EDIT borra y OCT cambia la condición. */
    if (held_step < RT8_MAX_STEPS) {
        if (pressed & BUTTON(EDIT)) {
            ENGINE_EDIT(rt8_clear_locks(&eng, (int)track, (int)held_step);
                        rt8_set_cond(&eng, (int)track, (int)held_step, RT8_C_NONE, 0, 0));
            held_used = 1;
        }
        if (pressed & BUTTON(OCT_DOWN)) cycle_cond(-1);
        if (pressed & BUTTON(OCT_UP)) cycle_cond(1);
    } else {
        if (pressed & BUTTON(HOME)) open_group(HOME);
        if (pressed & BUTTON(EDIT)) open_group(EDIT);
        if (pressed & BUTTON(ENV)) open_group(ENV);
        if (pressed & BUTTON(FX)) open_group(FX);
        unsigned pages_n = (tr->length + 15) / 16;
        if (keys_mode) {
            if (pressed & BUTTON(OCT_DOWN)) octave = clampi(octave - 1, -2, 2);
            if (pressed & BUTTON(OCT_UP)) octave = clampi(octave + 1, -2, 2);
        } else {
            if (pressed & BUTTON(OCT_DOWN)) step_page = (step_page + pages_n - 1) % pages_n;
            if (pressed & BUTTON(OCT_UP)) step_page = (step_page + 1) % pages_n;
        }
        if (step_page >= pages_n) step_page = 0;
    }

    /* Teclas */
    if (!glo_down) {
        if (keys_mode) {
            for (unsigned k = 0; k < 27; ++k)
                if (key_down & (1U << k)) play_key(k);
        } else {
            for (unsigned t = 0; t < 8; ++t)
                if (key_down & (1U << black_keys[t])) { track = t; ENGINE_EDIT(rt8_trigger(&eng, (int)t, 0)); }
            for (unsigned k = 0; k < 16; ++k) {
                uint32_t bit = 1U << white_keys[k];
                unsigned s = step_page * 16 + k;
                if (s >= tr->length) continue;
                if ((key_down & bit) && held_step == 255) { held_step = s; held_used = 0; }
                if ((key_up & bit) && held_step == s) {
                    if (!held_used) ENGINE_EDIT(rt8_set_trig(&eng, (int)track, (int)s, !tr->steps[s].on));
                    held_step = 255;
                }
            }
        }
    }

    /* Ruedas */
    int d;
    if ((d = c->encoders[ENC_ALGO]) != 0 && held_step == 255) {
        track = (unsigned)clampi((int)track + d, 0, RT8_TRACKS - 1);
        step_page = 0;
    }
    if ((d = c->encoders[ENC_PRESETS]) != 0) edit_dial(RT8_P_SAMPLE, d);
    if ((d = c->encoders[ENC_SELECT]) != 0) {
        if (held_step < RT8_MAX_STEPS) cycle_cond(d > 0 ? 1 : -1);
        else edit_dial(X_BPM, d);
    }
    for (unsigned i = 0; i < 4; ++i)
        if ((d = c->encoders[ENC_K1 + i]) != 0) { edit_dial(pages[page_now].p[i], d); touched_dial = i; }
}

/* ---------- puntos de entrada que llama el firmware ---------- */

void groove_screen_init(void)
{
    rt8_init(&eng, SR);
    for (unsigned i = 0; i < RT8_KIT_SIZE; ++i)
        rt8_set_sample_ulaw(&eng, (int)i, rt8_kit[i].ulaw, rt8_kit[i].len, RT8_KIT_RATE);
    if (load_pattern()) demo_pattern();   /* sin guardado válido: patrón de demo */
    update_solo();
    rt8_update_timing(&eng);
    engine_ready = 1;

    fm1_controls_init();
    for (unsigned key = 0; key < 41; ++key) fm1_led_set(key, 0);
    led_cache[0] = led_cache[1] = 0;
    fm1_screen_init();
    struct fm1_controls first;
    fm1_controls_read(&first);       /* descarta lo acumulado durante el arranque */
    prev_keys = first.keys;
    prev_buttons = first.buttons;
    redraw();
    frame_ms = fm1_millis();
}

void groove_screen_control(void)
{
    struct fm1_controls c;
    fm1_controls_read(&c);
    (void)groove_master_update(c.knob);

    int any_enc = 0;
    for (unsigned i = 0; i < 7; ++i) any_enc |= c.encoders[i] != 0;
    uint32_t now = fm1_millis();
    if (c.keys != prev_keys || c.buttons != prev_buttons || any_enc) {
        apply(&c);
        dirty = 1;
        save_pending = 1;
        last_edit_ms = now;
    }
    prev_keys = c.keys;
    prev_buttons = c.buttons;

    for (unsigned t = 0; t < RT8_TRACKS; ++t)
        if (eng.seq[t].step_shown != shown_steps[t]) { shown_steps[t] = eng.seq[t].step_shown; dirty = 1; }
    if (eng.playing != shown_playing) { shown_playing = eng.playing; dirty = 1; }
    if (notice && (int32_t)(now - notice_until) >= 0) { notice = 0; dirty = 1; }

    /* Autoguardado: parado y 2,5 s sin tocar nada (grabar en la flash
       silencia el audio un instante, por eso nunca mientras suena). */
    if (save_pending && !eng.playing && held_step == 255 && now - last_edit_ms >= 2500U) {
        save_pending = 0;
        if (save_pattern()) show_notice("ERROR AL GUARDAR", 2000);
        else show_notice("GUARDADO", 800);
        dirty = 1;
    }
    leds();
    if (dirty && now - frame_ms >= 30U) {
        dirty = 0;
        frame_ms = now;
        redraw();
    }
}

void groove_screen_tap(uint32_t now) { (void)now; }

void groove_screen_mmc(unsigned command)
{
    if (command == 2 || command == 3) ENGINE_EDIT(rt8_play(&eng));
    else if (command == 1 || command == 9) ENGINE_EDIT(rt8_stop(&eng));
}
