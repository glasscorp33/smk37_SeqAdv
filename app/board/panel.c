/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
 * Copyright (c) 2026 珠海笙科智能科技有限公司 (M-VAVE).
 * Connect the FM1 control API to the board scanner. */
#include "smk37_hw.h"
#include "fm1_lcd_hw.h"
#include "lcd.inc"

static uint32_t virtual_leds;
static uint16_t button_leds;
static uint8_t rgb_buffer[420] __attribute__((aligned(4)));
static uint32_t rgb_colors[16];
static unsigned rgb_dirty=0xffff;
static unsigned led_modes=~0U;
static const uint8_t rgb_map[16]={0,15,14,13,12,11,10,9,1,2,3,4,5,6,7,8};
/* PH8 is an encoder input on both boards, with no fitted TRS MIDI RX. */
uint8_t fm1_io_trs_midi_enabled(void) {return 0;}
void fm1_controls_init(void) {smk37_scan_init();led_modes=~0U;}
void fm1_controls_read(struct fm1_controls *state)
{
    smk37_scan_read();smk37_controls_snapshot(state);
    state->battery=smk37_battery_adc();
    /* LED slots follow the raw button IDs (scan.c led_map): 0 KNOB BANK,
     * 1 FADER BANK, 7 NOTE REPEAT. Only changes are written. */
    unsigned bank=smk37_fader_bank()!=0,pad=smk37_pad_steps()||smk37_pad_focus(),shift=smk37_shift_led()!=0;
    unsigned modes=bank|(pad<<1)|(shift<<2),changed=led_modes==~0U?7:modes^led_modes;
    if(changed&1)smk37_led(1,bank);
    if(changed&2)smk37_led(7,pad);
    if(changed&4)smk37_led(0,shift);
    led_modes=modes;
    for(unsigned i=0;i<16;++i) {
        unsigned key=smk37_screen_pad_key(i);
        unsigned on=key<27 && (virtual_leds&(1U<<key));
        smk37_rgb_set(i,smk37_pad_color(i,on));
    }
    smk37_rgb_service();
}
void fm1_led_set(unsigned key,int on)
{
    static const uint8_t physical[14]={4,5,14,8,9,9,13,10,12,3,6,15,16,17};
    if(key<14) {
        if(on)button_leds|=1U<<key;else button_leds&=~(1U<<key);
        /* ENV and LFO share one physical indicator. */
        smk37_led(physical[key],(key==4||key==5)?(button_leds&0x30)!=0:on);
    }
    else if(key<41) {
        unsigned bit=1U<<(key-14);
        if(on)virtual_leds|=bit;else virtual_leds&=~bit;
    }
}
void smk37_rgb_set(unsigned id,unsigned rgb)
{
    if(rgb_colors[id]!=rgb){rgb_colors[id]=rgb;rgb_dirty|=1U<<id;}
}
/* Pad LED frames: a WS2812 chain fed by SPI1 while IOMAP CON1 bit 4 routes
 * SPI1 to the LED pin ("PC10 RGB route" in fm1_lcd_hw.h), one byte per bit.
 *
 * Hardware test 2026-11-28 (M2): about every second pad change the whole
 * chain showed bright primary colours. Those frames are the intended frame
 * shifted by one bit: SPI1's data output keeps the level of the last bit it
 * shifted, and the LCD's last bit is often 1. Routing SPI1 to the LEDs then
 * puts a short high pulse on the line, the 36 zero bytes in front of the
 * colours (about 30-50 us) are shorter than the reset time of current
 * WS2812B parts (up to 280 us), so the pulse counts as the first data bit
 * and every LED takes its neighbour's last bit as its MSB. M1's colours had
 * even channel values, so the shift only dimmed them.
 *
 * FIX: before routing, shift one 0x00 byte with the LCD deselected, so the
 * line is low when the LEDs see it. The other modes (DIAG page, LED view)
 * exist to confirm this on hardware; see smk37_controls.h. */
static struct smk37_rgb_stats rgb_stats={.us_min=~0U};
static uint32_t rgb_end;
void smk37_rgb_stats_read(struct smk37_rgb_stats *out)
{
    *out=rgb_stats;out->lcd_recover=fm1_lcd_timeouts;
}
void smk37_rgb_mode(unsigned mode)
{
    if(mode<SMK37_RGB_MODES&&mode!=rgb_stats.mode) {
        rgb_stats=(struct smk37_rgb_stats){.us_min=~0U,.mode=mode};
        rgb_dirty=0xffff;   /* show the new mode at once */
    }
}
void smk37_rgb_service(void)
{
    if(!rgb_dirty)return;
    if(fm1_screen_pending()){++rgb_stats.wait_lcd;return;}
    /* WS2812 latch: at least 300 us of low line between two frames, or the
     * second frame only passes through the chain. */
    if(rgb_stats.sent && fm1_device_ticks()-rgb_end<24U*300U){++rgb_stats.wait_gap;return;}
    static const uint32_t nibble[16]={
        0xc0c0c0c0,0xf0c0c0c0,0xc0f0c0c0,0xf0f0c0c0,
        0xc0c0f0c0,0xf0c0f0c0,0xc0f0f0c0,0xf0f0f0c0,
        0xc0c0c0f0,0xf0c0c0f0,0xc0f0c0f0,0xf0f0c0f0,
        0xc0c0f0f0,0xf0c0f0f0,0xc0f0f0f0,0xf0f0f0f0};
    for(unsigned i=0;i<16;++i) {
        if(!(rgb_dirty&(1U<<i)))continue;
        unsigned rgb=rgb_colors[i],grb=((rgb&0xff00)<<8)|((rgb>>8)&0xff00)|(rgb&255);
        for(unsigned n=0;n<6;++n) {
            uint32_t word=nibble[(grb>>(20-4*n))&15];
            memcpy(rgb_buffer+36+24*rgb_map[i]+4*n,&word,4);
        }
    }
    /* One task owns SPI1: finish LCD, keep CS high during RGB DMA, restore. */
    uint32_t errors=fm1_lcd_timeouts,mode=rgb_stats.mode;
    if(fm1_lcd_last&1)++rgb_stats.high;
    if(mode==SMK37_RGB_OLD)fm1_lcd_deselect();
    else fm1_lcd_idle_byte(mode==SMK37_RGB_FIX?0x00:0xff);
    JL_IOMAP->CON1|=BIT(4);JL_SPI1->BAUD=8;
    JL_SPI1->CON|=BIT(14);fm1_device_fence();
    if(mode==SMK37_RGB_GAP) {
        /* Experiment only: at least 300 us of low line (the leading zero
         * bytes, repeated) after the forced high pulse, before the frame. */
        uint32_t t=fm1_device_ticks();
        for(unsigned n=0;n<32 && fm1_device_ticks()-t<24U*300U;++n) {
            JL_SPI1->CON|=BIT(14);fm1_device_fence();
            JL_SPI1->ADR=(uint32_t)(uintptr_t)rgb_buffer;JL_SPI1->CNT=36;fm1_lcd_wait();
        }
        JL_SPI1->CON|=BIT(14);fm1_device_fence();
    }
    const uint32_t flags=BIT(14)|BIT(15);
    uint32_t con=JL_SPI1->CON&~flags,baud=JL_SPI1->BAUD,iomap=JL_IOMAP->CON1;
    unsigned busy=display_pending;
    uint32_t start=fm1_device_ticks();
    JL_SPI1->ADR=(uint32_t)(uintptr_t)rgb_buffer;JL_SPI1->CNT=sizeof rgb_buffer;
    rgb_stats.con=JL_SPI1->CON;rgb_stats.baud=JL_SPI1->BAUD;rgb_stats.iomap=JL_IOMAP->CON1;
    fm1_lcd_wait();
    uint32_t us=(fm1_device_ticks()-start)/24U;
    unsigned which=((JL_SPI1->CON&~flags)!=con)|(JL_SPI1->BAUD!=baud)<<1|(JL_IOMAP->CON1!=iomap)<<2;
    if(which){++rgb_stats.regs;rgb_stats.regs_which=which;}
    if(busy||display_pending)++rgb_stats.busy;
    JL_IOMAP->CON1&=~BIT(4);JL_SPI1->BAUD=4;
    fm1_lcd_last=0;         /* every LED bit, so the frame, ends low */
    rgb_end=fm1_device_ticks();
    ++rgb_stats.sent;rgb_stats.us=us;
    if(us<rgb_stats.us_min)rgb_stats.us_min=us;
    if(us>rgb_stats.us_max)rgb_stats.us_max=us;
    if(errors==fm1_lcd_timeouts)rgb_dirty=0;else ++rgb_stats.timeouts;
}
