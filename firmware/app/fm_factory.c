/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* RITMO-8: sustituye a app/fm_factory.c de FM1 Open. Los 128 sonidos DX7 de
 * fábrica solo los usaba la interfaz oficial; aquí se deja una voz vacía para
 * que la librería siga teniendo a qué llamar, y se ahorra flash y 16 KB de RAM. */
#include "fm_patch.h"

static uint8_t blank_voice[128];

FM1_DSP_CODE const uint8_t *groove_fm_factory_raw(unsigned program)
{
    (void)program;
    return blank_voice;
}
FM1_DSP_CODE void groove_fm_factory(uint8_t p[156], unsigned program)
{
    groove_fm_unpack(p, groove_fm_factory_raw(program));
}
