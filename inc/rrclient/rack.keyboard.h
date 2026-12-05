// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_RACK_KEYBOARD_H
#define RRCLIENT_RACK_KEYBOARD_H
/*
 * QWERTY + ZXCVB musical keyboard, independent of GTK and sound devices.
 * Characters are physical-key labels; GTK translates Gdk hardware keycodes
 * before calling this API so layouts and Shift do not change note identity.
 * Callers own the MIDI/CV transport and must send ALL NOTES OFF on focus loss.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <rrclient/rack.voltage.h>
#define RR_RACK_KEY_BASE_NOTE 60u
typedef struct {
   uint8_t status,data1,data2; /* 0x90 velocity>0 note-on, 0x80 note-off */
   bool valid;
} rr_rack_midi_event_t;
typedef struct {
   uint8_t base_note;
   uint8_t velocity;
   uint8_t channel; /* 0..15, MIDI status nibble */
   uint8_t pressed[128]; /* note-down state prevents OS key repeat retrigger */
} rr_rack_keyboard_t;
static inline int rr_rack_keyboard_semitone(char key) {
   /* Lower piano octave: C4..B4 (Z-M white keys; S/D/G/H/J black).
    * Upper piano octave: C5..B5 (Q-U white keys; 2/3/5/6/7 black).
    */
   switch(key) {
   case 'z': return 0;  case 's': return 1;
   case 'x': return 2;  case 'd': return 3;
   case 'c': return 4;  case 'v': return 5;
   case 'g': return 6;  case 'b': return 7;
   case 'h': return 8;  case 'n': return 9;
   case 'j': return 10; case 'm': return 11;
   case 'q': return 12; case '2': return 13;
   case 'w': return 14; case '3': return 15;
   case 'e': return 16; case 'r': return 17;
   case '5': return 18; case 't': return 19;
   case '6': return 20; case 'y': return 21;
   case '7': return 22; case 'u': return 23;
   default: return -1;
   }
}
static inline rr_rack_midi_event_t rr_rack_keyboard_key(
     rr_rack_keyboard_t *kb,char key,bool down) {
   rr_rack_midi_event_t event={0};
   if(!kb)return event;
   int step=rr_rack_keyboard_semitone(key);
   int note=(int)kb->base_note+step;
   if(step<0||note<0||note>127)return event;
   if(!!kb->pressed[note]==!!down)return event;
   kb->pressed[note]=down?1u:0u;
   event=(rr_rack_midi_event_t){
      .status=(uint8_t)((down?0x90:0x80)|(kb->channel&15u)),
      .data1=(uint8_t)note,
      .data2=down?(kb->velocity?kb->velocity:100):0,
      .valid=true
   };
   return event;
}
/* Drain note-offs on focus loss, tab switch or disconnect. Cursor holds
 * the next note to inspect; call until event.valid is false. */
static inline rr_rack_midi_event_t rr_rack_keyboard_release_next(
     rr_rack_keyboard_t *kb,unsigned *cursor) {
   rr_rack_midi_event_t event={0};
   if(!kb||!cursor)return event;
   for(unsigned note=*cursor;note<128;note++) {
      if(!kb->pressed[note])continue;
      kb->pressed[note]=0;
      *cursor=note+1;
      return (rr_rack_midi_event_t){
         .status=(uint8_t)(0x80|(kb->channel&15u)),
         .data1=(uint8_t)note,.data2=0,.valid=true
      };
   }
   *cursor=128;
   return event;
}
static inline rr_rack_voltage_t rr_rack_midi_pitch_cv(unsigned note) {
   rr_rack_voltage_t port={.channels=1,.kind=RR_RACK_VOLT_PITCH};
   port.volts[0]=rr_rack_midi_to_voct(note);
   return port;
}
static inline rr_rack_voltage_t rr_rack_midi_gate_cv(bool on) {
   rr_rack_voltage_t port={.channels=1,.kind=RR_RACK_VOLT_GATE};
   port.volts[0]=rr_rack_gate_voltage(on);
   return port;
}
#endif
