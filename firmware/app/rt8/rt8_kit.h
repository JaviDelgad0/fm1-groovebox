/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RT8_KIT_H
#define RT8_KIT_H
#include <stdint.h>

#define RT8_KIT_SIZE 8
#define RT8_KIT_RATE 16000

struct rt8_kit_sample {
    const uint8_t *ulaw;
    uint32_t       len;
    const char    *name;
};
extern const struct rt8_kit_sample rt8_kit[RT8_KIT_SIZE];

#endif
