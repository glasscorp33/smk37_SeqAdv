/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include "fm_patch.h"

#include <string.h>

/* Browser simulator only (the firmware has no factory bank since M1.5; see
 * app/fm_library.c). Immutable data: 32 voices of the stock factory bank. */
#include "factory_dx7_packed.inc"
/* Standard 128-byte VMEM voice to the expanded 156-byte layout. */
FM1_DSP_CODE void groove_fm_unpack(uint8_t p[156], const uint8_t b[128])
{
    for (unsigned op=0;op<6;++op) {
        const uint8_t *v=b+op*17; uint8_t *q=p+op*21;
        memcpy(q,v,11); q[11]=v[11]&3U; q[12]=(v[11]>>2)&3U;
        q[13]=v[12]&7U; q[20]=(v[12]>>3)&15U;
        q[14]=v[13]&3U; q[15]=(v[13]>>2)&7U; q[16]=v[14];
        q[17]=v[15]&1U; q[18]=(v[15]>>1)&31U; q[19]=v[16];
    }
    memcpy(p+126,b+102,8); p[134]=b[110]&31U;
    p[135]=b[111]&7U; p[136]=(b[111]>>3)&1U;
    memcpy(p+137,b+112,4); p[141]=b[116]&1U;
    p[142]=(b[116]>>1)&7U; p[143]=(b[116]>>4)&7U;
    memcpy(p+144,b+117,11); p[155]=63;
}

FM1_DSP_CODE void groove_fm_factory(uint8_t patch[156], unsigned program)
{
    uint8_t raw[128], stack[FACTORY_STACK];
    unsigned voice=program%32U /* SeqAdv M0: bank truncated to 32 voices */, out=0;
    for(unsigned i=factory_offsets[voice];i<factory_offsets[voice+1];++i) {
        unsigned depth=0;stack[depth++]=factory_tokens[i];
        do {
            unsigned token=stack[--depth];
            if(token<128) {
                unsigned field=out<102 ? (out%6U)*17U+out/6U : out;
                raw[field]=(uint8_t)token;++out;
            }
            else {
                unsigned pair=(token-128)*2;
                stack[depth++]=factory_pairs[pair+1];
                stack[depth++]=factory_pairs[pair];
            }
        } while(depth);
    }
    groove_fm_unpack(patch,raw);
}
