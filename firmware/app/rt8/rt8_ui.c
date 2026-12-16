/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 *
 * RITMO-8 — interfaz en el FM-1 (sustituye a app/screen.c del firmware oficial).
 * La fuente de 5x7 procede de app/screen.c de FM1 Open (GPL-3.0 con la misma
 * excepción de enlace).
 *
 * Controles (v0.1):
 *   16 teclas blancas ......... pasos de la página visible (tocar = poner/quitar)
 *   SEQ ....................... siguiente página de pasos (1-16, 17-32...)
 *   8 primeras teclas negras .. elegir pista y oírla
 *   GLO + tecla negra ......... silenciar/activar pista
 *   OCT- / OCT+ ............... pista anterior / siguiente
 *   PLAY ...................... play / stop
 *   REC (mantener) ............ FILL
 *   SELECT .................... mueve el cursor por los parámetros
 *   PRESETS ................... cambia el valor del parámetro elegido
 *   ALGORITHM / K1-K4 ......... acceso directo a TUNE / DEC CUT RES LVL
 *   mantener paso + ruedas .... parameter lock en ese paso
 *   mantener paso + EDIT ...... cambia la condición del paso
 *   mantener paso + LFO ....... borra locks y condición del paso
 *   HOME + SELECT / ALGO ...... tempo / swing
 *   HOME + K1 / K2 ............ longitud / velocidad de la pista
 *   SAVE ...................... guardar ya (además se guarda solo al parar)
 *   potenciómetro ............. volumen general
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

/* Teclas: 27 notas (F3..G5). Las 16 blancas son los pasos; las negras, pistas. */
static const uint8_t white_keys[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
static const uint8_t black_keys[8] = {1, 3, 5, 8, 10, 13, 15, 17};

/* Colores RGB565 */
enum { BG = 0x0000, PANEL = 0x18e3, TEXT = 0xef5d, DIM = 0x738e, ACCENT = 0x07ff,
       AMBER = 0xfd20, GREEN = 0x07e0, RED = 0xf800, WHITE = 0xffff };
static const uint16_t track_color[8] = {0xfba5, 0xff06, 0x07bf, 0x3c9f, 0x4eae, 0xac9f, 0xed18, 0x06d4};

/* Ruedas físicas del FM-1 (índice en fm1_controls.encoders) */
enum { ENC_SELECT = 0, ENC_ALGO = 1, ENC_K1 = 2, ENC_K2 = 3, ENC_K3 = 4, ENC_K4 = 5, ENC_PRESETS = 6 };

/* Lista de parámetros por la que se mueve SELECT (dos columnas de 5). */
/* Página 1: sample y envolvente de volumen. Página 2: filtro y color. */
static const uint8_t param_list[RT8_P_COUNT] = {
    RT8_P_SAMPLE, RT8_P_TUNE, RT8_P_START, RT8_P_LENGTH, RT8_P_LEVEL,
    RT8_P_ATTACK, RT8_P_DECAY, RT8_P_SUSTAIN, RT8_P_RELEASE, RT8_P_GATE,
    RT8_P_FTYPE, RT8_P_CUTOFF, RT8_P_RESO, RT8_P_FENV, RT8_P_DRIVE,
    RT8_P_FATTACK, RT8_P_FDECAY};
/* Accesos directos: rueda -> parámetro (255 = sin acceso directo). */
static const uint8_t direct_param[7] = {255, RT8_P_TUNE, RT8_P_DECAY, RT8_P_CUTOFF, RT8_P_RESO, RT8_P_LEVEL, 255};
static const char *const direct_tag[RT8_P_COUNT] = {
    [RT8_P_TUNE] = "AL", [RT8_P_DECAY] = "K1", [RT8_P_CUTOFF] = "K2", [RT8_P_RESO] = "K3", [RT8_P_LEVEL] = "K4"};

/* Condiciones que se recorren con EDIT */
static const uint8_t cond_presets[][3] = {
    {RT8_C_NONE, 0, 0}, {RT8_C_PROB, 50, 0}, {RT8_C_PROB, 25, 0}, {RT8_C_PROB, 75, 0},
    {RT8_C_RATIO, 1, 2}, {RT8_C_RATIO, 2, 2}, {RT8_C_RATIO, 1, 4}, {RT8_C_RATIO, 4, 4},
    {RT8_C_FILL, 0, 0}, {RT8_C_NOT_FILL, 0, 0}, {RT8_C_FIRST, 0, 0}, {RT8_C_NOT_FIRST, 0, 0},
    {RT8_C_PRE, 0, 0}, {RT8_C_NOT_PRE, 0, 0},
};
#define N_COND (sizeof cond_presets / sizeof cond_presets[0])

static rt8_engine eng;
static volatile uint8_t engine_ready;

static unsigned track, cursor, step_page, held_step = 255, held_used, last_param = 255;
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

/* ---------- escena ---------- */

static unsigned step_value(unsigned t, unsigned s, unsigned p, unsigned *locked)
{
    const rt8_step *st = &eng.pat.tracks[t].steps[s];
    for (unsigned i = 0; i < st->nlocks; ++i)
        if (st->lock_param[i] == p) { *locked = 1; return st->lock_val[i]; }
    *locked = 0;
    return eng.pat.tracks[t].params[p];
}

static void param_text(unsigned p, unsigned v, char *out)
{
    if (p == RT8_P_SAMPLE) {
        const char *n = rt8_kit[v % RT8_KIT_SIZE].name;
        strcpy(out, n);
    } else if (p == RT8_P_TUNE) {
        int st = (int)v - 64;
        if (st > 24) st = 24;
        if (st < -24) st = -24;
        if (st > 0) { out[0] = '+'; number(out + 1, st); } else number(out, st);
    } else if (p == RT8_P_FTYPE) {
        strcpy(out, v == 0 ? "LP" : v == 1 ? "BP" : "HP");
    } else if (p == RT8_P_FENV) {
        int a = (int)v - 64;
        if (a > 0) { out[0] = '+'; number(out + 1, a); } else number(out, a);
    } else if (p == RT8_P_GATE && v >= 127) {
        strcpy(out, "INF");
    } else number(out, (int)v);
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

static void scene(void)
{
    char buf[24];
    const rt8_pattern *pat = &eng.pat;
    unsigned base = step_page * 16;

    /* Cabecera */
    fill(0, 0, 240, 22, PANEL);
    text(6, 4, "RITMO-8", 2, ACCENT);
    number(buf, pat->tempo_x10 / 10);
    unsigned n = (unsigned)strlen(buf);
    buf[n] = '.'; number(buf + n + 1, pat->tempo_x10 % 10);
    text(150, 8, buf, 1, TEXT);
    if (eng.playing) fill(222, 6, 10, 10, GREEN); else fill(222, 6, 10, 10, DIM);
    if (eng.fill) text(186, 8, "FILL", 1, AMBER);
    if (notice) {
        fill(0, 0, 240, 22, AMBER);
        text(6, 8, notice, 1, BG);
    }

    /* Rejilla: 8 pistas x 16 pasos */
    for (unsigned t = 0; t < RT8_TRACKS; ++t) {
        int y = 26 + (int)t * 12;
        const rt8_track *tr = &pat->tracks[t];
        uint16_t c = tr->mute ? DIM : track_color[t];
        if (t == track) fill(0, y - 1, 30, 11, c);
        const char *nm = rt8_kit[tr->params[RT8_P_SAMPLE] % RT8_KIT_SIZE].name;
        buf[0] = (char)('1' + t); buf[1] = ' '; buf[2] = nm[0]; buf[3] = nm[0] ? nm[1] : 0; buf[4] = 0;
        text(3, y + 1, buf, 1, t == track ? BG : c);
        for (unsigned s = 0; s < 16; ++s) {
            int x = 32 + (int)s * 13;
            unsigned abs = base + s;
            const rt8_step *st = &tr->steps[abs];
            uint16_t cell = abs >= tr->length ? BG : st->on ? c : PANEL;
            if (eng.playing && abs == eng.seq[t].step_shown && abs < tr->length) fill(x - 1, y - 1, 13, 11, WHITE);
            fill(x, y, 11, 9, cell);
            if (st->on && st->nlocks) fill(x + 4, y + 3, 3, 3, BG);
            if (st->on && st->cond) fill(x, y, 3, 3, AMBER);
        }
    }

    /* Línea de información */
    int y = 126;
    fill(0, y - 2, 240, 1, PANEL);
    if (held_step < RT8_MAX_STEPS) {
        const rt8_step *st = &pat->tracks[track].steps[held_step];
        strcpy(buf, "PASO ");
        number(buf + 5, (int)held_step + 1);
        text(6, y + 2, buf, 1, AMBER);
        cond_text(st, buf);
        text(70, y + 2, "COND", 1, DIM);
        text(100, y + 2, buf, 1, AMBER);
        strcpy(buf, "LOCKS ");
        number(buf + 6, st->nlocks);
        text(160, y + 2, buf, 1, DIM);
    } else {
        const rt8_track *tr = &pat->tracks[track];
        strcpy(buf, "PISTA ");
        number(buf + 6, (int)track + 1);
        text(6, y + 2, buf, 1, track_color[track]);
        strcpy(buf, "LEN ");
        number(buf + 4, tr->length);
        strcat(buf, " X");
        strcat(buf, rt8_speed_names[tr->speed]);
        text(70, y + 2, buf, 1, DIM);
        strcpy(buf, "PAG ");
        number(buf + 4, (int)step_page + 1);
        strcat(buf, "/");
        number(buf + strlen(buf), (tr->length + 15) / 16);
        text(186, y + 2, buf, 1, DIM);
    }

    /* 10 parámetros por página, en dos columnas. SELECT mueve el cursor. */
    unsigned first = cursor < 10 ? 0 : 10;
    for (unsigned i = first; i < RT8_P_COUNT && i < first + 10; ++i) {
        unsigned p = param_list[i];
        unsigned j = i - first;
        int px = j < 5 ? 0 : 120, py = 142 + (int)(j % 5) * 19;
        unsigned locked = 0;
        unsigned v = held_step < RT8_MAX_STEPS ? step_value(track, held_step, p, &locked) : pat->tracks[track].params[p];
        uint16_t c = locked ? AMBER : TEXT;
        if (i == cursor) {
            fill(px + 1, py - 3, 118, 18, PANEL);
            fill(px + 1, py - 3, 3, 18, ACCENT);
            if (!locked) c = ACCENT;
        }
        text(px + 7, py, rt8_param_names[p], 1, c);
        param_text(p, v, buf);
        text(px + 40, py, buf, 1, c);
        if (direct_tag[p]) text(px + 100, py, direct_tag[p], 1, DIM);
        unsigned max = p == RT8_P_SAMPLE ? RT8_KIT_SIZE - 1 : rt8_param_max[p];
        fill(px + 7, py + 9, 90, 2, 0x2945);
        fill(px + 7, py + 9, (int)(90 * v / (max ? max : 1)), 2, c);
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
    for (unsigned s = 0; s < 16; ++s) {
        unsigned abs = step_page * 16 + s;
        unsigned on = abs < tr->length && tr->steps[abs].on;
        if (eng.playing && abs == eng.seq[track].step_shown) on = !on;
        if (on) notes |= 1U << white_keys[s];
    }
    notes |= 1U << black_keys[track];
    if (eng.playing) buttons |= BUTTON(PLAY);
    if (eng.fill) buttons |= BUTTON(REC);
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

/* ---------- entradas ---------- */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void edit_param(unsigned p, int delta)
{
    int max = p == RT8_P_SAMPLE ? RT8_KIT_SIZE - 1 : rt8_param_max[p];
    last_param = p;
    for (unsigned i = 0; i < RT8_P_COUNT; ++i)      /* el cursor sigue a lo que tocas */
        if (param_list[i] == p) cursor = i;
    if (held_step < RT8_MAX_STEPS) {
        unsigned locked;
        int v = clampi((int)step_value(track, held_step, p, &locked) + delta, 0, max);
        ENGINE_EDIT(rt8_set_trig(&eng, (int)track, (int)held_step, 1);
                    rt8_set_lock(&eng, (int)track, (int)held_step, (rt8_param)p, v));
        held_used = 1;
    } else {
        uint8_t *slot = &eng.pat.tracks[track].params[p];
        *slot = (uint8_t)clampi((int)*slot + delta, 0, max);
    }
}

static void apply(const struct fm1_controls *c)
{
    uint32_t pressed = c->buttons & ~prev_buttons;
    uint32_t key_down = c->keys & ~prev_keys, key_up = prev_keys & ~c->keys;

    if (pressed & BUTTON(PLAY)) {
        if (eng.playing) ENGINE_EDIT(rt8_stop(&eng));
        else ENGINE_EDIT(rt8_play(&eng));
    }
    unsigned fill_on = (c->buttons & BUTTON(REC)) != 0;
    if (fill_on != eng.fill) ENGINE_EDIT(rt8_set_fill(&eng, (int)fill_on));
    if (pressed & BUTTON(OCT_DOWN)) track = (track + 7) % 8;
    if (pressed & BUTTON(OCT_UP)) track = (track + 1) % 8;
    unsigned pages = (eng.pat.tracks[track].length + 15) / 16;
    if (pressed & BUTTON(SEQ)) step_page = (step_page + 1) % pages;
    if (step_page >= pages) step_page = 0;
    if (pressed & BUTTON(SAVE)) {
        if (eng.playing) show_notice("PARA (STOP) PARA GUARDAR", 1500);
        else { show_notice(save_pattern() ? "ERROR AL GUARDAR" : "GUARDADO", 1200); save_pending = 0; }
    }

    for (unsigned t = 0; t < 8; ++t)
        if (key_down & (1U << black_keys[t])) {
            if (c->buttons & BUTTON(GLO)) eng.pat.tracks[t].mute ^= 1;
            else { track = t; ENGINE_EDIT(rt8_trigger(&eng, (int)t, 0)); }
        }

    for (unsigned k = 0; k < 16; ++k) {
        uint32_t bit = 1U << white_keys[k];
        unsigned s = step_page * 16 + k;
        if (s >= eng.pat.tracks[track].length) continue;
        if ((key_down & bit) && held_step == 255) { held_step = s; held_used = 0; }
        if ((key_up & bit) && held_step == s) {
            if (!held_used) {
                rt8_step *st = &eng.pat.tracks[track].steps[s];
                ENGINE_EDIT(rt8_set_trig(&eng, (int)track, (int)s, !st->on));
            }
            held_step = 255;
        }
    }

    if (held_step < RT8_MAX_STEPS && (pressed & BUTTON(EDIT))) {
        rt8_step *st = &eng.pat.tracks[track].steps[held_step];
        unsigned cur = 0;
        for (unsigned i = 0; i < N_COND; ++i)
            if (cond_presets[i][0] == st->cond && cond_presets[i][1] == st->cond_a && cond_presets[i][2] == st->cond_b)
                cur = i;
        cur = (cur + 1) % N_COND;
        ENGINE_EDIT(rt8_set_trig(&eng, (int)track, (int)held_step, 1);
                    rt8_set_cond(&eng, (int)track, (int)held_step, (rt8_cond)cond_presets[cur][0],
                                 cond_presets[cur][1], cond_presets[cur][2]));
        held_used = 1;
    }
    if (held_step < RT8_MAX_STEPS && (pressed & BUTTON(LFO))) {
        ENGINE_EDIT(rt8_clear_locks(&eng, (int)track, (int)held_step);
                    rt8_set_cond(&eng, (int)track, (int)held_step, RT8_C_NONE, 0, 0));
        held_used = 1;
    }

    for (unsigned i = 0; i < 7; ++i) {
        int d = c->encoders[i];
        if (!d) continue;
        if (c->buttons & BUTTON(HOME)) {
            if (i == ENC_SELECT) eng.pat.tempo_x10 = (uint16_t)clampi((int)eng.pat.tempo_x10 + d * 10, 300, 3000);
            if (i == ENC_ALGO) eng.pat.swing = (uint8_t)clampi((int)eng.pat.swing + d, 50, 75);
            if (i == ENC_SELECT || i == ENC_ALGO) ENGINE_EDIT(rt8_update_timing(&eng));
            rt8_track *tr = &eng.pat.tracks[track];
            if (i == ENC_K1) tr->length = (uint8_t)clampi((int)tr->length + d, 1, RT8_MAX_STEPS);
            if (i == ENC_K2) tr->speed = (uint8_t)clampi((int)tr->speed + d, 0, RT8_SPEEDS - 1);
        } else if (i == ENC_SELECT) {
            cursor = (unsigned)clampi((int)cursor + d, 0, RT8_P_COUNT - 1);
        } else if (i == ENC_PRESETS) {
            edit_param(param_list[cursor], d);
        } else if (direct_param[i] < RT8_P_COUNT) {
            edit_param(direct_param[i], d);
        }
    }
}

/* ---------- puntos de entrada que llama el firmware ---------- */

void groove_screen_init(void)
{
    rt8_init(&eng, SR);
    for (unsigned i = 0; i < RT8_KIT_SIZE; ++i)
        rt8_set_sample_ulaw(&eng, (int)i, rt8_kit[i].ulaw, rt8_kit[i].len, RT8_KIT_RATE);
    if (load_pattern()) demo_pattern();   /* sin guardado válido: patrón de demo */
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
