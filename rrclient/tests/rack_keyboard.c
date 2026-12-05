// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include <rrclient/rack.keyboard.h>
int main(void) {
   rr_rack_keyboard_t kb={.base_note=60,.velocity=91,.channel=2};
   assert(rr_rack_keyboard_semitone('z')==0);
   assert(rr_rack_keyboard_semitone('s')==1);
   assert(rr_rack_keyboard_semitone('m')==11);
   assert(rr_rack_keyboard_semitone('q')==12);
   assert(rr_rack_keyboard_semitone('u')==23);
   assert(rr_rack_keyboard_semitone('!')==-1);
   rr_rack_midi_event_t evt=rr_rack_keyboard_key(&kb,'z',true);
   assert(evt.valid && evt.status==0x92 && evt.data1==60 && evt.data2==91);
   assert(!rr_rack_keyboard_key(&kb,'z',true).valid); /* repeat suppression */
   assert(rr_rack_keyboard_key(&kb,'q',true).data1==72);
   rr_rack_voltage_t pitch=rr_rack_midi_pitch_cv(72);
   assert(pitch.channels==1 && pitch.kind==RR_RACK_VOLT_PITCH);
   assert(pitch.volts[0]==1.0);
   rr_rack_voltage_t gate=rr_rack_midi_gate_cv(true);
   assert(gate.kind==RR_RACK_VOLT_GATE && gate.volts[0]==10.0);
   evt=rr_rack_keyboard_key(&kb,'z',false);
   assert(evt.valid && evt.status==0x82 && evt.data1==60 && evt.data2==0);
   assert(!rr_rack_keyboard_key(&kb,'z',false).valid);
   unsigned cursor=0;
   evt=rr_rack_keyboard_release_next(&kb,&cursor);
   assert(evt.valid && evt.status==0x82 && evt.data1==72);
   assert(!rr_rack_keyboard_release_next(&kb,&cursor).valid);
   assert(!rr_rack_keyboard_key(&kb,'!',true).valid);
   puts("PASS: QWERTY/ZXCVB keyboard, MIDI note-on/off, repeats and 1V/oct/GATE");
   return 0;
}
