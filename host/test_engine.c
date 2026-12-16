/* Pruebas automáticas del motor RITMO-8 (se ejecutan en GitHub en cada cambio).
 *   cc -std=c99 -o test host/test_engine.c core/rt8_engine.c && ./test */
#include "../core/rt8_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR 44118
static int fails;
#define CHECK(c, msg) do { if (c) printf("ok    %s\n", msg); else { printf("FALLO %s\n", msg); fails++; } } while (0)

static int16_t noise[SR], sine[SR];

static double energy(rt8_engine *e, int n)
{
    int16_t *b = malloc(n * 2); rt8_render(e, b, n);
    double s = 0; for (int i = 0; i < n; i++) s += (double)b[i] * b[i];
    free(b); return s / n;
}

static void setup(rt8_engine *e)
{
    rt8_init(e, SR);
    rt8_set_sample(e, 0, noise, SR, SR);
    rt8_set_sample(e, 1, sine, SR, SR);
}

int main(void)
{
    unsigned r = 1;
    for (int i = 0; i < SR; i++) {
        r = r * 1103515245u + 12345u;
        noise[i] = (int16_t)((int)(r >> 16) - 32768) / 2;
        sine[i] = (int16_t)(12000 * ((i / 100) % 2 ? 1 : -1));   /* cuadrada 220 Hz */
    }
    static rt8_engine e;

    /* 1. Longitud y velocidad por pista (polirritmia) */
    setup(&e);
    e.pat.tracks[0].length = 3;  e.pat.tracks[0].speed = 4;   /* x1 */
    e.pat.tracks[1].length = 16; e.pat.tracks[1].speed = 6;   /* x2 */
    e.pat.tracks[2].length = 16; e.pat.tracks[2].speed = 2;   /* x1/2 */
    rt8_play(&e);
    int steps16 = 48;                      /* 48 semicorcheas a 120 BPM */
    int n = (int)(e.step_even * steps16) - 10;   /* justo antes del paso 49 */
    int16_t *tmp = malloc(n * 2); rt8_render(&e, tmp, n); free(tmp);
    CHECK(e.seq[0].loop == 16 && e.seq[0].step == 0, "pista de 3 pasos da 16 vueltas en 48 pasos");
    CHECK(e.seq[1].loop == 6, "pista a velocidad x2 da 6 vueltas en 48 pasos");
    printf("      (pista x1/2: vuelta %u, paso %u)\n", e.seq[2].loop, e.seq[2].step);
    CHECK(e.seq[2].loop == 1 && e.seq[2].step == 8, "pista a x1/2 va por el paso 8 de su 2a vuelta");

    /* 2. GATE + RELEASE acortan la nota */
    setup(&e);
    e.pat.tracks[0].params[RT8_P_GATE] = 40;       /* nota corta */
    e.pat.tracks[0].params[RT8_P_RELEASE] = 0;
    rt8_trigger(&e, 0, 0);
    double early = energy(&e, SR / 50);
    (void)energy(&e, SR / 5);
    double late = energy(&e, SR / 10);
    printf("      (antes %.3g, después %.3g)\n", early, late);
    CHECK(early > 1e5 && late < early * 0.01, "GATE corto + REL 0: la nota se apaga sola");

    /* 3. ADSR: sustain bajo baja el nivel tras la caída */
    setup(&e);
    e.pat.tracks[0].params[RT8_P_DECAY] = 20;
    e.pat.tracks[0].params[RT8_P_SUSTAIN] = 30;
    rt8_trigger(&e, 0, 0);
    double a0 = energy(&e, 200);
    (void)energy(&e, SR / 4);
    double a1 = energy(&e, 2000);
    double ratio = a1 / a0;   /* esperado ~ (30/127)^2 ≈ 0.056 */
    CHECK(ratio > 0.02 && ratio < 0.12, "SUSTAIN 30: el nivel se queda en ~24 %");

    /* 4. Tipos de filtro: paso alto quita graves de la cuadrada */
    setup(&e);
    e.pat.tracks[0].params[RT8_P_SAMPLE] = 1;
    e.pat.tracks[0].params[RT8_P_CUTOFF] = 60;   /* ~520 Hz, por encima de la nota (220 Hz) */
    rt8_trigger(&e, 0, 0); double lp = energy(&e, 4000);
    e.pat.tracks[0].params[RT8_P_FTYPE] = 2;
    rt8_trigger(&e, 0, 0); double hp = energy(&e, 4000);
    e.pat.tracks[0].params[RT8_P_FTYPE] = 1;
    rt8_trigger(&e, 0, 0); double bp = energy(&e, 4000);
    printf("      (LP %.3g HP %.3g BP %.3g)\n", lp, hp, bp);
    CHECK(lp > hp * 2, "corte por encima de la nota: el paso bajo conserva más que el paso alto");
    CHECK(bp > 0 && bp < lp + hp, "paso banda funciona");

    /* 5. Envolvente de filtro abre un filtro cerrado */
    setup(&e);
    e.pat.tracks[0].params[RT8_P_CUTOFF] = 30;
    rt8_trigger(&e, 0, 0); double closed = energy(&e, 2000);
    e.pat.tracks[0].params[RT8_P_FENV] = 127;
    e.pat.tracks[0].params[RT8_P_FDECAY] = 90;
    rt8_trigger(&e, 0, 0); double opened = energy(&e, 2000);
    CHECK(opened > closed * 2, "FENV positivo abre el filtro");

    /* 6. Sanitize repara datos corruptos */
    setup(&e);
    memset(&e.pat, 0xFF, sizeof e.pat);
    rt8_sanitize(&e.pat);
    int okp = e.pat.tracks[3].length == 64 && e.pat.tracks[3].speed == 6 &&
              e.pat.tracks[3].steps[5].nlocks <= 4 && e.pat.tracks[3].params[RT8_P_FTYPE] == 2 &&
              e.pat.tempo_x10 == 3000;
    CHECK(okp, "sanitize deja un patrón corrupto dentro de rango");
    rt8_play(&e);
    double z = energy(&e, SR / 10);
    CHECK(z == z, "un patrón saneado suena sin NaN ni cuelgues");

    printf(fails ? "\n%d PRUEBAS FALLIDAS\n" : "\nTodas las pruebas OK\n", fails);
    return fails ? 1 : 0;
}
