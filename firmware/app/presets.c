/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* RITMO-8: sustituye a app/presets.c de FM1 Open. Los proyectos de demostración
 * de fábrica solo se cargaban desde la interfaz oficial, que RITMO-8 reemplaza. */
#include "instrument.h"
#include <stddef.h>

const char *groove_factory_name(unsigned index)
{
    (void)index;
    return NULL;
}
int groove_factory_build(unsigned index, struct groove_project *p)
{
    (void)index; (void)p;
    return GROOVE_PROJECT_INVALID;
}
