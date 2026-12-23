/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Whole firmware (simulator sources) under ASan/UBSan: random panel actions,
 * clock, damaged editor frames, power cuts. The calibration area of the Flash
 * must never change. usage: fuzz_panel first_seed last_seed actions */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void sim_boot(unsigned); int sim_smk37(unsigned,unsigned,int); const float *sim_render(void); uint8_t *sim_file(void); int sim_midi_from(unsigned,unsigned);
void sim_seqadv_sound(unsigned); uint32_t sim_seqadv_out(void); uint8_t *sim_flash(void); const char *sim_smk37_pad_labels(void); uint32_t seqadv_leds(void); void sim_midi_capture(unsigned);
static uint32_t s; static unsigned rnd(unsigned n){ s^=s<<13; s^=s>>17; s^=s<<5; return s%n; }
int main(int c,char**v){
  unsigned from=atoi(v[1]),to=atoi(v[2]),acts=atoi(v[3]); uint8_t keep[0x2000]; static uint8_t held[8][256];
  for(unsigned seed=from;seed<to;++seed){ s=seed*2654435761u+1; sim_boot(1); sim_seqadv_sound(2); memset(held,0,sizeof held);
    for(unsigned i=0;i<0x2000;++i) sim_flash()[0x44000+i]=(uint8_t)(i*7+seed); memcpy(keep,sim_flash()+0x44000,0x2000);
    for(unsigned i=0;i<acts;++i){
      static const uint8_t kinds[]={0,0,0,1,1,3,3,3,4,4,7,2,6}; unsigned k=kinds[rnd(13)], id=rnd(k==0?18:k==1?37:k==3||k==2?16:k==4?8:k==7?6:1);
      if(k==4) sim_smk37(k,id,(int)rnd(9)-4); else if(k==7||k==2||k==6) sim_smk37(k,id,(int)rnd(128));
      else { held[k][id]^=1; sim_smk37(k,id,held[k][id]?1+(int)rnd(127):0); }
      if(!rnd(40)){ uint8_t*f=sim_file(); f[0]=(uint8_t[]){0xf8,0xfa,0xfb,0xfc}[rnd(4)]; sim_midi_from(1+rnd(2),1); }
      if(!rnd(25)){ uint8_t*f=sim_file(); unsigned n=10+rnd(rnd(4)?40:900),sum=0; f[0]=0xf0;f[1]=0x7d;f[2]='S';f[3]='Q';f[4]=1;f[5]=1+rnd(3);f[6]=rnd(128); for(unsigned j=7;j<n-2;++j) f[j]=rnd(3)?rnd(4):rnd(128); f[7]=1+rnd(3); for(unsigned j=1;j<n-2;++j) sum+=f[j]; f[n-2]=(128-(sum&127))&127; f[n-1]=0xf7; sim_midi_from(1,n); }
      if(!rnd(400)) sim_boot(0),memset(held,0,sizeof held);           /* power cut */
      if(!rnd(900)){ for(unsigned k2=0;k2<8;++k2)for(unsigned j=0;j<256;++j) if(held[k2][j]){held[k2][j]=0;sim_smk37(k2,j,0);} for(unsigned j=0;j<344*8;++j) sim_render(); }  /* hands off: autosave */
      for(unsigned r=rnd(6);r--;) sim_render(); while(sim_seqadv_out()); (void)sim_smk37_pad_labels();
      if(memcmp(keep,sim_flash()+0x44000,0x2000)){ printf("CALIBRATION TOUCHED seed %u\n",seed); return 1; }
    } }
  printf("seeds %u..%u ok\n",from,to-1); return 0; }
