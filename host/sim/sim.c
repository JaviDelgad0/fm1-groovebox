/* Simulador de la interfaz de RITMO-8 en el ordenador: genera capturas en .ppm.
   cc -I host/sim/inc -I core -I firmware/app/rt8 -o sim host/sim/sim.c firmware/app/rt8/rt8_ui.c firmware/app/rt8/rt8_kit.c core/rt8_engine.c */
#include "fm1.h"
#include "instrument.h"
#include <stdio.h>
#include <string.h>
static uint16_t fb[240*240]; static uint32_t now_ms; static struct fm1_controls in; static uint8_t led[41];
void fm1_controls_init(void){} void fm1_screen_init(void){}
void fm1_controls_read(struct fm1_controls *s){ *s=in; memset(in.encoders,0,sizeof in.encoders); }
void fm1_led_set(unsigned k,int on){ if(k<41) led[k]=on; }
uint32_t fm1_millis(void){ return now_ms; }
uint32_t fm1_device_irq_save(void){return 0;} void fm1_device_irq_restore(uint32_t f){(void)f;}
int groove_master_update(unsigned a){(void)a;return 0;}
int fm1_screen_blit(unsigned x,unsigned y,unsigned w,unsigned h,const uint16_t*p,size_t n){ (void)n; for(unsigned r=0;r<h;r++) memcpy(fb+(y+r)*240+x,p+r*w,w*2); return 0;}
void rt8_fw_render(int32_t*);
static void tick(int ms){ int32_t buf[256]; for(int i=0;i<ms;i++){ now_ms++; if(i%3==0) rt8_fw_render(buf); groove_screen_control(); } }
static void save(const char*name){ FILE*f=fopen(name,"wb"); fprintf(f,"P6 240 240 255\n"); for(int i=0;i<240*240;i++){ uint16_t c=fb[i]; unsigned char px[3]={(c>>11)<<3,((c>>5)&63)<<2,(c&31)<<3}; fwrite(px,1,3,f);} fclose(f);}
enum { OCT_DOWN, OCT_UP, FX, SCL, ENV, LFO, EDIT, GLO, HOME, SAVE, ARP, SEQ, PLAY, REC };
int main(void){
 groove_screen_init(); tick(50); save("s0.ppm");
 in.buttons=1<<PLAY; tick(5); in.buttons=0; tick(600); save("s1.ppm");
 /* elegir pista 4 (hat): tecla negra 4 = key 8 */ in.keys=1<<8; tick(5); in.keys=0; tick(40);
 /* mantener paso 3 (key 4) y girar rueda 3 (CUT) y EDIT */ in.keys=1<<4; tick(5); in.encoders[3]=-30; tick(5); in.buttons=1<<EDIT; tick(5); in.buttons=0; tick(40); save("s2.ppm");
 in.keys=0; tick(40);
 /* SELECT baja 6 (a CUT) y PRESETS sube */ in.encoders[0]=6; tick(5); in.encoders[6]=-20; tick(40); save("s3.ppm");
 printf("leds:"); for(int i=0;i<41;i++) printf("%d",led[i]); printf("\n"); return 0; }
