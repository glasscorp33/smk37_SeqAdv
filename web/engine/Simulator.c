/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Browser platform adapter: in-memory display, storage and MIDI input. */
#include "fm_patch.h"
#include "internal.h"
#include "sampledrum.h"
#include "fm1_sea.h"
#include "fm1_engine_control.h"
#include "audio_output.h"
#include "fm1_audio_io.h"
#include "smk37_controls.h"
#include <string.h>
#include <stdlib.h>

#ifdef __wasm__
#define EXPORT(name) __attribute__((export_name(name)))
#else
#define EXPORT(name)
#endif

enum { FLASH_BYTES = GROOVE_FLASH_BYTES, MIDI_QUEUE = 64, STATE_BYTES = 225 };
static struct fm1_controls controls;
static unsigned smk37_mode;
static uint16_t pixels[240 * 240];
static uint8_t leds[41], flash[FLASH_BYTES], state[STATE_BYTES];
static uint8_t file_buffer[GROOVE_PROJECT_TUNED_BYTES];
static uint32_t now_ms, frame_revision, frame_dirty, flash_revision;
static uint64_t frames;
static unsigned gate, midi_read, midi_write, midi_reset;
static uint8_t radio_features, radio_role;
static struct { uint8_t data[3], count; } midi[MIDI_QUEUE];
static int32_t previous[FM1_BLOCK_WORDS];
static float output[FM1_BLOCK_WORDS];
static int16_t *sample_input;
static uint8_t *sample_encoded;
static unsigned sample_frames, sample_bytes;
/* SeqAdv dedicated firmware (M1.5): the stock screens, project storage,
 * presets, samples, DX7 library and MIDI router are gone from app/. The
 * exports below that served them stay, so sdk/Simulator.js (hash-pinned)
 * keeps working, but they report "not supported" (-1) or neutral values.
 * The simulator runs SeqAdv from boot, like the device. */

void fm1_web_pause(void) { ++gate; }
void fm1_web_resume(void) { if (gate) --gate; }
void fm1_engine_stats_read(struct fm1_engine_stats *stats)
{
    if (!stats) return;
    memset(stats, 0, sizeof *stats);
    stats->submitted = stats->completed = (uint32_t)(frames / FM1_BLOCK_FRAMES);
}
void fm1_control_request(void) {}
void fm1_audio_stats_read(struct fm1_audio_stats *stats)
{
    if (!stats) return;
    memset(stats, 0, sizeof *stats);
    stats->blocks = (uint32_t)(frames / FM1_BLOCK_FRAMES);
}
uint32_t fm1_millis(void) { return now_ms; }
void fm1_controls_init(void) {}
void fm1_controls_read(struct fm1_controls *value)
{
    if(smk37_mode) {
        smk37_controls_snapshot(value);
        value->keys|=controls.keys;value->buttons|=controls.buttons;
        for(unsigned i=0;i<7;++i)value->encoders[i]+=controls.encoders[i];
        value->battery=controls.battery;
    } else *value = controls;
    memset(controls.encoders, 0, sizeof controls.encoders);
    /* The stock screen applied the MASTER knob on every pass; the firmware
     * no longer does (its output stays muted). Keep the simulator audible. */
    (void)groove_master_update(controls.knob);
}
void fm1_led_set(unsigned key, int on) { if (key < sizeof leds) leds[key] = on != 0; }
/* Track 16-row bands until the browser consumes the next display update. */
static void screen_changed(unsigned y, unsigned h)
{
    if (!h) return;
    unsigned first = y / 16, bands = (y + h - 1) / 16 - first + 1;
    frame_dirty |= ((1U << bands) - 1U) << first;
    ++frame_revision;
}
void fm1_screen_init(void) { memset(pixels, 0, sizeof pixels); screen_changed(0, 240); }
void fm1_screen_fill(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t color)
{
    if (x > 240 || y > 240 || w > 240 - x || h > 240 - y) return;
    for (unsigned r = 0; r < h; ++r)
        for (unsigned c = 0; c < w; ++c) pixels[(y + r) * 240 + x + c] = color;
    if (w) screen_changed(y, h);
}
int fm1_screen_blit(unsigned x, unsigned y, unsigned w, unsigned h,
                    const uint16_t *source, size_t count)
{
    if (!source || x > 240 || y > 240 || w > 240 - x || h > 240 - y || count < w * h) return -1;
    for (unsigned r = 0; r < h; ++r)
        memcpy(pixels + (y + r) * 240 + x, source + r * w, w * 2);
    if (w) screen_changed(y, h);
    return 0;
}
/* Browser pixel copies complete immediately. */
int fm1_screen_pending(void) { return 0; }
int fm1_screen_submit(unsigned x, unsigned y, unsigned w, unsigned h,
                      uint16_t *source, size_t count)
{
    if (!w || !h || w > 240U || h > 240U || w * h > FM1_SCREEN_DMA_PIXELS) return -1;
    int result = fm1_screen_blit(x, y, w, h, source, count);
    if (!result)
        for (unsigned i = 0; i < w * h; ++i)
            source[i] = (uint16_t)((source[i] << 8) | (source[i] >> 8));
    return result;
}
/* Settings work in the preview; discovery and links require the real radio. */
int fm1_bluetooth_configure(unsigned features)
{
    if (features & ~(FM1_BT_AUDIO | FM1_BT_MIDI)) return -1;
    radio_features = (uint8_t)features;
    return 0;
}
void fm1_bluetooth_get_status(struct fm1_bluetooth_status *value)
{
    if (!value) return;
    memset(value, 0, sizeof *value);
    value->features = radio_features;
}
int fm1_ble_set_role(enum fm1_ble_role role)
{
    if (role != FM1_BLE_PERIPHERAL && role != FM1_BLE_CENTRAL) return -1;
    radio_role = (uint8_t)role;
    return 0;
}
int fm1_ble_scan(void) { return -3; }
int fm1_ble_connect(unsigned index) { (void)index; return -3; }
int fm1_ble_disconnect(void) { return -3; }
int fm1_ble_forget_bonds(void) { return -3; }
void fm1_ble_get_status(struct fm1_ble_status *value)
{
    if (!value) return;
    memset(value, 0, sizeof *value);
    value->role = radio_role;
}
int fm1_ble_get_device(unsigned index, struct fm1_ble_device *value)
{ (void)index; if (value) memset(value, 0, sizeof *value); return -1; }
uint32_t fm1_flash_size(void) { return sizeof flash; }
int fm1_flash_read(uint32_t at, void *data, size_t bytes)
{
    if (!data || at > sizeof flash || bytes > sizeof flash - at) return FM1_FLASH_INVALID;
    memcpy(data, flash + at, bytes); return 0;
}
int fm1_flash_write(uint32_t at, const void *data, size_t bytes)
{
    if (!data || at > sizeof flash || bytes > sizeof flash - at) return FM1_FLASH_INVALID;
    const uint8_t *source = data;
    for (size_t i = 0; i < bytes; ++i)
        if ((flash[at + i] & source[i]) != source[i]) return FM1_FLASH_NEEDS_ERASE;
    memcpy(flash + at, data, bytes); ++flash_revision; return 0;
}
int fm1_flash_erase(uint32_t at)
{
    if (at % FM1_FLASH_SECTOR_BYTES || at > sizeof flash - FM1_FLASH_SECTOR_BYTES) return FM1_FLASH_INVALID;
    memset(flash + at, 255, FM1_FLASH_SECTOR_BYTES); ++flash_revision; return 0;
}
const uint8_t *fm1_flash_map(uint32_t at, size_t bytes)
{ return at <= sizeof flash && bytes <= sizeof flash - at ? flash + at : NULL; }
int fm1_flash_invalidate(uint32_t at, size_t bytes)
{ return at <= sizeof flash && bytes <= sizeof flash - at ? 0 : FM1_FLASH_INVALID; }
/* Optional test capture; the ordinary offline workbench has no live outputs. */
static struct { uint8_t port, bytes, data[128]; } midi_capture[64];
static unsigned capture_read, capture_write, capture_on, midi_ready = 7, midi_busy;
static unsigned midi_source = FM1_MIDI_USB;
unsigned fm1_midi_output_ports(void) { return 7; }
unsigned fm1_midi_input_ports(void) { return 6; }
unsigned fm1_midi_ready_ports(void) { return midi_ready; }
unsigned fm1_midi_input_source(void) { return midi_source; }
int fm1_midi_send_port(unsigned port, const uint8_t *data, size_t bytes)
{
    if (port >= 3 || !(midi_ready & (1U << port)) || !data || !bytes || bytes > 128) return -1;
    if ((midi_busy & (1U << port)) || (capture_on && capture_write - capture_read == 64)) return -2;
    if (capture_on) {
        unsigned at = capture_write++ & 63U;
        midi_capture[at].port = (uint8_t)port; midi_capture[at].bytes = (uint8_t)bytes;
        memcpy(midi_capture[at].data, data, bytes);
    }
    fm1_web_seqadv_sent(port, data, bytes);
    return 0;
}
int fm1_midi_send(const uint8_t *data, size_t bytes)
{
    for (unsigned p = 0; p < 3; ++p) if (midi_ready & (1U << p)) {
        int r = fm1_midi_send_port(p, data, bytes); if (r) return r;
    }
    return 0;
}
EXPORT("sim_midi_capture") void sim_midi_capture(unsigned enable)
{ capture_on = enable != 0; capture_read = capture_write = 0; }
EXPORT("sim_midi_ports") void sim_midi_ports(unsigned ready, unsigned busy)
{ midi_ready = ready & 7; midi_busy = busy & 7; }
/* Encoded result: port in bits 8..9, byte count in bits 0..7; data in sim_file. */
EXPORT("sim_midi_output") unsigned sim_midi_output(void)
{
    if (capture_read == capture_write) return 0;
    unsigned at = capture_read++ & 63U, n = midi_capture[at].bytes;
    memcpy(file_buffer, midi_capture[at].data, n);
    return n | (unsigned)midi_capture[at].port << 8;
}
EXPORT("sim_midi_setting") unsigned sim_midi_setting(unsigned track, unsigned parameter)
{ (void)track; (void)parameter; return 0; }
EXPORT("sim_midi_edit") void sim_midi_edit(unsigned track, unsigned parameter, int delta)
{ (void)track; (void)parameter; (void)delta; }

int fm1_midi_post(const uint8_t *data, size_t bytes)
{
    if (!data || !bytes || bytes > 3 || data[0] < 128) return -1;
    unsigned status = data[0], count = 0;
    if (status < 0xf0) count = (status & 0xe0) == 0xc0 ? 2 : 3;
    else if (status == 0xf1 || status == 0xf3) count = 2;
    else if (status == 0xf2) count = 3;
    else if (bytes == 3 && (status == 0xf8 || (status >= 0xfa && status <= 0xfc))) count = 3; /* decoded BLE timestamp */
    else if (status == 0xf6 || status == 0xf8 || status == 0xfa || status == 0xfb ||
             status == 0xfc || status == 0xfe || status == 0xff) count = 1;
    if (bytes != count) return -1;
    for (size_t i = 1; i < bytes; ++i) if (data[i] >= 128) return -1;
    unsigned next = (midi_write + 1) % MIDI_QUEUE;
    if (next == midi_read) { midi_read = midi_write; midi_reset = 1; return -1; }
    memcpy(midi[midi_write].data, data, bytes); midi[midi_write].count = (uint8_t)bytes;
    midi_write = next; return 0;
}
static void send(const uint8_t *data, unsigned bytes)
{ fm1_web_midi(data, bytes); }
EXPORT("sim_boot") void sim_boot(unsigned clear)
{
    /* Bit 0 clears storage; bit 1 previews the device startup animation. */
    if (clear & 1U) {
        memset(flash, 255, sizeof flash);
        unsigned bytes;
        const uint8_t *factory = sampledrum_factory(&bytes);
        if (bytes <= GROOVE_SAMPLE_BYTES) memcpy(flash + GROOVE_SAMPLE_OFFSET, factory, bytes);
        ++flash_revision;
    }
    smk37_mode=0;
    memset(&controls, 0, sizeof controls); controls.battery = 900; controls.knob = 1023;
    memset(leds, 0, sizeof leds); memset(previous, 0, sizeof previous);
    capture_read = capture_write = capture_on = midi_busy = 0; midi_ready = 7; midi_source = FM1_MIDI_USB;
    now_ms = 0; frames = 0; gate = midi_read = midi_write = midi_reset = 0;
    fm1_output_reset();
    radio_features = FM1_BT_AUDIO | FM1_BT_MIDI;
    radio_role = FM1_BLE_PERIPHERAL;
    fm1_web_init();
    fm1_web_control();
}
EXPORT("sim_control") void sim_control(unsigned kind, unsigned index, int value)
{
    if (kind == 0 && index < 14) {
        if (value) controls.buttons |= 1U << index; else controls.buttons &= ~(1U << index);
    } else if (kind == 1 && index < 27) {
        if (value) controls.keys |= 1U << index; else controls.keys &= ~(1U << index);
    } else if (kind == 2 && index < 7 && value >= -127 && value <= 127)
        controls.encoders[index] = (int16_t)value;
    else if (kind == 3 && index == 0 && value >= 0 && value <= 1023) {
        controls.knob = (uint16_t)value;
    }
    else return;
    fm1_web_control();
}
EXPORT("sim_release") void sim_release(void)
{
    if(smk37_mode)smk37_controls_panic();   /* SeqAdv: end live notes and held states */
    controls.keys = controls.buttons = 0;
    memset(controls.encoders, 0, sizeof controls.encoders); fm1_web_control();
}
EXPORT("sim_smk37") int sim_smk37(unsigned kind,unsigned id,int value)
{
    if(kind>SMK37_FADER || id>=37 || value < -127 || value>127)return -1;
    if(kind!=SMK37_ENCODER && value<0)return -1;
    smk37_mode=1;smk37_control_event(kind,id,value);fm1_web_control();return 0;
}
/* Bit 0: FADER BANK lit (SeqAdv track bank B). */
EXPORT("sim_smk37_state") unsigned sim_smk37_state(void)
{ return (smk37_fader_bank()?1U:0U)|(smk37_mode<<2)|((unsigned)controls.knob<<16); }
EXPORT("sim_smk37_session") unsigned sim_smk37_session(unsigned track)
{ return groove_track_role(track)|(groove_midi_input_channel(track)<<8); }
/* The stock key/pad instrument assignment no longer exists. */
EXPORT("sim_smk37_instruments") unsigned sim_smk37_instruments(void)
{ return (7U<<3)|(groove_midi_input_channel(0)<<6)|(groove_midi_input_channel(7)<<10)|(2U<<14)|(2U<<17); }
/* SeqAdv: the page shows no pad colours, so each pad shows what it does
 * (track select/mute, step, note). The page shows a pad's label only when
 * its bit is set here. */
void seqadv_pad_label(unsigned pad, char out[8]);
EXPORT("sim_smk37_pad_labels") const char *sim_smk37_pad_labels(void)
{
    static char labels[16][8];
    for (unsigned pad = 0; pad < 16; ++pad) seqadv_pad_label(pad, labels[pad]);
    return &labels[0][0];
}
EXPORT("sim_smk37_pad_notes") unsigned sim_smk37_pad_notes(void) { return 0xffffU; }
EXPORT("sim_clear") void sim_clear(void)
{
    /* Clear project slots and their staging sector, not the sample bank.
     * Keep the monitor setting when restarting the browser instruments. */
    unsigned level = controls.knob;
    memset(flash, 255, GROOVE_SAMPLE_OFFSET); ++flash_revision;
    sim_boot(0);
    sim_control(3, 0, (int)level);
}
EXPORT("sim_panic") void sim_panic(void)
{
    sim_release(); midi_read = midi_write = midi_reset = 0;
    const uint8_t reset = 255; send(&reset, 1); memset(previous, 0, sizeof previous);
}
EXPORT("sim_tap_tempo") void sim_tap_tempo(void) {}
EXPORT("sim_open") int sim_open(unsigned target) { (void)target; return -1; }
EXPORT("sim_preset") int sim_preset(unsigned slot) { (void)slot; return -1; }
/* No stock LCD hit targets or knob labels. */
static const uint8_t web_none[128];
EXPORT("sim_lcd_targets") const void *sim_lcd_targets(void) { return web_none; }
EXPORT("sim_lcd_count") unsigned sim_lcd_count(void) { return 0; }
EXPORT("sim_lcd_context") unsigned sim_lcd_context(void) { return 0; }
EXPORT("sim_lcd_mask") unsigned sim_lcd_mask(void) { return 0; }
EXPORT("sim_lcd") int sim_lcd(unsigned context, unsigned action, unsigned index, unsigned owner, int delta)
{ (void)context; (void)action; (void)index; (void)owner; (void)delta; return -1; }
EXPORT("sim_knobs") const char *sim_knobs(void) { return (const char *)web_none; }
EXPORT("sim_step_first") unsigned sim_step_first(void) { return 0; }
EXPORT("sim_step") int sim_step(unsigned step, unsigned toggle) { (void)step; (void)toggle; return -1; }
EXPORT("sim_project_name") const char *sim_project_name(void)
{
    static char name[13]; groove_project_name(name); return name;
}
EXPORT("sim_preset_position") unsigned sim_preset_position(void) { return 0; }
EXPORT("sim_project_dirty") unsigned sim_project_dirty(void) { return groove_project_dirty(); }
EXPORT("sim_edit_revision") uint32_t sim_edit_revision(void) { return groove_edit_revision(); }
EXPORT("sim_project_revision") uint32_t sim_project_revision(void) { return 0; }
EXPORT("sim_count_in") unsigned sim_count_in(void) { return groove_sequence_count_in(); }
EXPORT("sim_select") int sim_select(unsigned track, unsigned source) { (void)track; (void)source; return -1; }
EXPORT("sim_block_frames") unsigned sim_block_frames(void) { return FM1_BLOCK_FRAMES; }
/* Read-only acceptance state; note 255 means the arpeggiator gate is closed. */
extern unsigned groove_arp_test_note(unsigned track);
EXPORT("sim_arp") unsigned sim_arp(unsigned track)
{
    return groove_arp_test_note(track) | (groove_arp_enabled(track) << 8) |
           (groove_arp_setting(track, 0) << 9) | (groove_arp_setting(track, 1) << 11) |
           (groove_arp_setting(track, 2) << 13) | (groove_arp_setting(track, 3) << 15) |
           (groove_arp_setting(track, 4) << 17) | (groove_arp_setting(track, 5) << 23);
}
EXPORT("sim_render") const float *sim_render(void)
{
    /* Preserve one block of output latency. */
    for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i) output[i] = (float)previous[i] * (1.0f / 8388608.0f);
    if (midi_reset) { const uint8_t reset = 255; send(&reset, 1); midi_reset = 0; }
    while (midi_read != midi_write) {
        send(midi[midi_read].data, midi[midi_read].count); midi_read = (midi_read + 1) % MIDI_QUEUE;
    }
    (void)fm1_engine_render(previous, FM1_BLOCK_FRAMES);
    fm1_output_mix(previous);
    frames += FM1_BLOCK_FRAMES; uint32_t next = (uint32_t)(frames * 1000U / 44100U);
    unsigned poll = now_ms / 10U != next / 10U; now_ms = next;
    if (poll) { fm1_web_tick(); fm1_web_control(); }
    else if (fm1_web_seqadv_due(now_ms)) fm1_web_control(); /* as the scan interrupt does */
    return output;
}
EXPORT("sim_state") const uint8_t *sim_state(void)
{
    memset(state, 0, 8);                 /* stock UI snapshot: track, page, cursor... */
    for (unsigned t = 0; t < GROOVE_TRACKS; ++t) {
        struct groove_view v; groove_get_view(t, state[2], &v); unsigned at = 8 + t * 20;
        state[at] = v.type; state[at + 1] = v.program; state[at + 2] = v.volume; state[at + 3] = v.level;
        state[at + 4] = v.muted; state[at + 5] = v.solo; state[at + 6] = v.playing; state[at + 7] = v.play_step;
        state[at + 8] = v.clock_mode; state[at + 9] = v.clock_state;
        state[at + 10] = (uint8_t)v.tempo; state[at + 11] = (uint8_t)(v.tempo >> 8);
        memcpy(state + at + 12, &v.active_steps, 8);
        state[209 + t] = v.sequence_length;
        state[217 + t] = v.next_length;
    }
    memcpy(state + 168, leds, sizeof leds); return state;
}
EXPORT("sim_pixels") const uint16_t *sim_pixels(void) { return pixels; }
EXPORT("sim_frame_revision") uint32_t sim_frame_revision(void) { return frame_revision; }
EXPORT("sim_frame_changes") unsigned sim_frame_changes(void)
{ unsigned dirty = frame_dirty; frame_dirty = 0; return dirty; }
EXPORT("sim_flash") uint8_t *sim_flash(void) { return flash; }
EXPORT("sim_flash_revision") uint32_t sim_flash_revision(void) { return flash_revision; }
EXPORT("sim_file") uint8_t *sim_file(void) { return file_buffer; }
EXPORT("sim_factory") const uint8_t *sim_factory(void)
{ return sampledrum_factory(NULL); }
EXPORT("sim_factory_size") unsigned sim_factory_size(void)
{ unsigned bytes; (void)sampledrum_factory(&bytes); return bytes; }
EXPORT("sim_sample_alloc") int16_t *sim_sample_alloc(unsigned frames)
{
    free(sample_input); free(sample_encoded); sample_encoded = NULL; sample_input = NULL;
    sample_bytes = sample_frames = 0;
    if (!frames || frames > SAMPLE_DRUM_MAX_FRAMES) return NULL;
    sample_input = malloc(((frames + 319U) / 320U) * 640U);
    if (sample_input) sample_frames = frames;
    return sample_input;
}
EXPORT("sim_sample_encode") const uint8_t *sim_sample_encode(void)
{
    free(sample_encoded);
    sample_encoded = sampledrum_encode(sample_input, sample_frames, &sample_bytes);
    return sample_encoded;
}
EXPORT("sim_sample_bytes") unsigned sim_sample_bytes(void) { return sample_bytes; }
EXPORT("sim_sample_bank") int sim_sample_bank(unsigned bytes) { (void)bytes; return -1; }
EXPORT("sim_export") int sim_export(void) { return -1; }
EXPORT("sim_import") int sim_import(unsigned bytes) { (void)bytes; return -1; }
EXPORT("sim_library_read") int sim_library_read(unsigned bank) { (void)bank; return -1; }
EXPORT("sim_library_write") int sim_library_write(unsigned bank) { (void)bank; return -1; }
EXPORT("sim_factory_name") const char *sim_factory_name(unsigned index) { (void)index; return NULL; }
EXPORT("sim_factory_project") int sim_factory_project(unsigned index) { (void)index; return -1; }
EXPORT("sim_patch_export") int sim_patch_export(void) { return -1; }
EXPORT("sim_patch_import") int sim_patch_import(void) { return -1; }
EXPORT("sim_timbre_export") int sim_timbre_export(void) { return -1; }
EXPORT("sim_timbre_import") int sim_timbre_import(void) { return -1; }
EXPORT("sim_library_load") int sim_library_load(unsigned track, unsigned program)
{ (void)track; (void)program; return -1; }
EXPORT("sim_midi_from") int sim_midi_from(unsigned source, unsigned bytes)
{
    if (source >= 3 || !bytes || bytes > 1024) return -1;
    if (bytes <= 3) {
        unsigned status = file_buffer[0], n = status < 0xf0 ? ((status & 0xe0) == 0xc0 ? 2 : 3)
            : status == 0xf1 || status == 0xf3 ? 2 : status == 0xf2 ? 3
            : status == 0xf6 || status == 0xf8 || status == 0xfa || status == 0xfb || status == 0xfc || status == 0xfe || status == 0xff ? 1 : 0;
        if (status < 128 || n != bytes) return -1;
        for (unsigned i = 1; i < bytes; ++i) if (file_buffer[i] >= 128) return -1;
        fm1_app_midi_received(source, file_buffer, bytes); return 0;
    }
    if (file_buffer[0] != 0xf0 || file_buffer[bytes - 1] != 0xf7) return -1;
    midi_source = source; fm1_app_sysex(file_buffer, bytes); midi_source = FM1_MIDI_USB;
    fm1_web_control(); return 0;
}
EXPORT("sim_midi") int sim_midi(unsigned bytes) { return sim_midi_from(FM1_MIDI_USB, bytes); }

/* The browser has no hardware streams; the same APP mixer still runs. */
int fm1_usb_audio_read(int32_t *pcm, unsigned frames, uint16_t gains[2])
{
    if (!pcm || !gains || frames != FM1_BLOCK_FRAMES) return -1;
    gains[0] = gains[1] = 0;
    return 0;
}
int fm1_bluetooth_audio_read(int16_t *pcm, unsigned frames)
{ return pcm && frames == FM1_BLOCK_FRAMES ? 0 : -1; }
int fm1_usb_audio_write(const int32_t *pcm, unsigned frames)
{ return pcm && frames == FM1_BLOCK_FRAMES ? 0 : -1; }
