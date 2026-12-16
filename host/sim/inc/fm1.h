#ifndef FM1_H
#define FM1_H
#include <stddef.h>
#include <stdint.h>
#define FM1_AUDIO_CODE
#define FM1_BLOCK_FRAMES 128
#define FM1_SCREEN_WIDTH 240U
#define FM1_SCREEN_HEIGHT 240U
struct fm1_controls { uint32_t keys, buttons; int16_t encoders[7]; uint16_t knob, battery; };
void fm1_controls_init(void);
void fm1_controls_read(struct fm1_controls *state);
void fm1_led_set(unsigned key, int on);
uint32_t fm1_millis(void);
void fm1_screen_init(void);
int fm1_screen_blit(unsigned x, unsigned y, unsigned w, unsigned h, const uint16_t *pixels, size_t count);
uint32_t fm1_flash_size(void);
int fm1_flash_read(uint32_t offset, void *data, size_t bytes);
int fm1_flash_write(uint32_t offset, const void *data, size_t bytes);
int fm1_flash_erase(uint32_t offset);
#endif
