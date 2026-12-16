/*
 * Prueba en el ordenador: carga el kit, programa un patrón que usa
 * parameter locks y trigs condicionales, y lo guarda en un WAV.
 *
 *   make demo && ./demo samples demo.wav
 */
#include "../core/rt8_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR 32000

static const char *kit[8] = {
    "00_bombo", "01_caja", "02_palmas", "03_hat_cerrado",
    "04_hat_abierto", "05_tom", "06_aro", "07_campana"
};

/* Lector de WAV mínimo: PCM 16 bits mono. */
static int16_t *load_wav(const char *path, uint32_t *len, uint32_t *sr)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        fclose(f); return NULL;
    }
    int16_t *data = NULL; *len = 0; *sr = SR;
    unsigned char ch[8];
    while (fread(ch, 1, 8, f) == 8) {
        uint32_t sz = ch[4] | ch[5] << 8 | ch[6] << 16 | (uint32_t)ch[7] << 24;
        if (!memcmp(ch, "fmt ", 4)) {
            unsigned char fmt[16];
            if (fread(fmt, 1, 16, f) != 16) break;
            *sr = fmt[4] | fmt[5] << 8 | fmt[6] << 16 | (uint32_t)fmt[7] << 24;
            fseek(f, sz - 16, SEEK_CUR);
        } else if (!memcmp(ch, "data", 4)) {
            data = malloc(sz);
            *len = (uint32_t)(fread(data, 1, sz, f) / 2);
            break;
        } else {
            fseek(f, sz + (sz & 1), SEEK_CUR);
        }
    }
    fclose(f);
    return data;
}

static void write_u32(FILE *f, uint32_t v) { fputc(v, f); fputc(v >> 8, f); fputc(v >> 16, f); fputc(v >> 24, f); }
static void write_u16(FILE *f, uint16_t v) { fputc(v, f); fputc(v >> 8, f); }

static void save_wav(const char *path, const int16_t *x, uint32_t n)
{
    FILE *f = fopen(path, "wb");
    fwrite("RIFF", 1, 4, f); write_u32(f, 36 + n * 2); fwrite("WAVEfmt ", 1, 8, f);
    write_u32(f, 16); write_u16(f, 1); write_u16(f, 1); write_u32(f, SR);
    write_u32(f, SR * 2); write_u16(f, 2); write_u16(f, 16);
    fwrite("data", 1, 4, f); write_u32(f, n * 2);
    fwrite(x, 2, n, f);
    fclose(f);
}

/* Atajo: pone trigs con una cadena tipo "x...x...x...x..." */
static void pattern(rt8_engine *e, int track, const char *s)
{
    for (int i = 0; s[i] && i < RT8_MAX_STEPS; i++)
        rt8_set_trig(e, track, i, s[i] != '.');
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "samples";
    const char *out = argc > 2 ? argv[2] : "demo.wav";
    static rt8_engine e;
    rt8_init(&e, SR);

    for (int i = 0; i < 8; i++) {
        char path[512]; uint32_t len, sr;
        snprintf(path, sizeof path, "%s/%s.wav", dir, kit[i]);
        int16_t *d = load_wav(path, &len, &sr);
        if (!d) { fprintf(stderr, "no encuentro %s\n", path); return 1; }
        rt8_set_sample(&e, i, d, len, sr);
    }

    e.pat.tempo_x10 = 1240;
    e.pat.swing = 56;

    /* Pista 1: bombo. El último paso solo suena en vueltas impares (2:2). */
    pattern(&e, 0, "x...x...x...x.x.");
    rt8_set_cond(&e, 0, 14, RT8_C_RATIO, 2, 2);

    /* Pista 2: caja, más un redoble que solo aparece con FILL. */
    pattern(&e, 1, "....x.......x.xx");
    rt8_set_cond(&e, 1, 14, RT8_C_FILL, 0, 0);
    rt8_set_cond(&e, 1, 15, RT8_C_FILL, 0, 0);
    rt8_set_lock(&e, 1, 15, RT8_P_TUNE, 70);

    /* Pista 3: palmas solo en la cuarta vuelta de cada cuatro (4:4). */
    pattern(&e, 2, "............x...");
    rt8_set_cond(&e, 2, 12, RT8_C_RATIO, 4, 4);

    /* Pista 4: hats cerrados con p-locks de filtro y volumen paso a paso,
       y algunos golpes con probabilidad. */
    pattern(&e, 3, "xxxxxxxxxxxxxxxx");
    e.pat.tracks[3].params[RT8_P_DECAY] = 40;
    e.pat.tracks[3].params[RT8_P_SUSTAIN] = 0;
    for (int s = 0; s < 16; s++) {
        rt8_set_lock(&e, 3, s, RT8_P_CUTOFF, 70 + (s * 37) % 57);
        rt8_set_lock(&e, 3, s, RT8_P_LEVEL, (s % 4 == 2) ? 105 : 70);
        if (s % 4 == 3) rt8_set_cond(&e, 3, s, RT8_C_PROB, 60, 0);
    }

    /* Pista 5: hat abierto en el contratiempo. */
    pattern(&e, 4, "..x...x...x...x.");
    e.pat.tracks[4].params[RT8_P_DECAY] = 60;
    e.pat.tracks[4].params[RT8_P_SUSTAIN] = 0;
    e.pat.tracks[4].params[RT8_P_LEVEL] = 80;

    /* Pista 6: tom convertido en línea de bajo con p-locks de afinación
       y un poco de saturación. */
    pattern(&e, 5, "x..x..x...x..x..");
    e.pat.tracks[5].params[RT8_P_TUNE] = 52;
    e.pat.tracks[5].params[RT8_P_CUTOFF] = 80;
    e.pat.tracks[5].params[RT8_P_RESO] = 60;
    e.pat.tracks[5].params[RT8_P_DRIVE] = 40;
    rt8_set_lock(&e, 5, 3, RT8_P_TUNE, 55);
    rt8_set_lock(&e, 5, 6, RT8_P_TUNE, 59);
    rt8_set_lock(&e, 5, 10, RT8_P_TUNE, 50);
    rt8_set_lock(&e, 5, 13, RT8_P_TUNE, 57);
    rt8_set_lock(&e, 5, 13, RT8_P_CUTOFF, 105);

    /* Pista 7: aro con probabilidad; el siguiente paso usa PRE
       (solo suena si el anterior sonó). */
    pattern(&e, 6, ".....x.x......x.");
    rt8_set_cond(&e, 6, 5, RT8_C_PROB, 50, 0);
    rt8_set_cond(&e, 6, 7, RT8_C_PRE, 0, 0);

    /* Pista 8: campana, cada 2 vueltas, con un acorde de p-locks de tono. */
    pattern(&e, 7, "x.....x.....x...");
    rt8_set_cond(&e, 7, 0, RT8_C_RATIO, 1, 2);
    rt8_set_cond(&e, 7, 6, RT8_C_PRE, 0, 0);
    rt8_set_cond(&e, 7, 12, RT8_C_PRE, 0, 0);
    rt8_set_lock(&e, 7, 6, RT8_P_TUNE, 67);
    rt8_set_lock(&e, 7, 12, RT8_P_TUNE, 71);
    e.pat.tracks[7].params[RT8_P_LEVEL] = 60;

    /* 8 vueltas; FILL activado en la última. */
    float loop_samples = SR * 60.0f / 124.0f * 4.0f;
    uint32_t total = (uint32_t)(loop_samples * 8 + SR);
    int16_t *buf = malloc(total * sizeof *buf);
    rt8_play(&e);
    uint32_t done = 0;
    while (done < total) {
        if (done >= (uint32_t)(loop_samples * 7)) rt8_set_fill(&e, 1);
        if (done >= (uint32_t)(loop_samples * 8)) rt8_stop(&e);
        uint32_t n = total - done < 256 ? total - done : 256;
        rt8_render(&e, buf + done, (int)n);
        done += n;
    }
    save_wav(out, buf, total);
    printf("Guardado %s (%.1f s, %u vueltas)\n", out, (float)total / SR, e.seq[0].loop);
    return 0;
}
