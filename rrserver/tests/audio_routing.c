// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../audio.routing.h"

int main(void) {
   rrserver_audio_route_t state;
   char error[256];
   assert(rrserver_audio_routing_parse(rrserver_audio_routing_default(),
                                       &state,error,sizeof(error)));
   assert(state.remote_rx && state.serial_rx);
   const char *custom="[audio-routing]\nversion=1\n"
      "rig.rx -> remote.rx=false\nrig.rx -> serial.rx=true\n";
   assert(rrserver_audio_routing_apply(custom));
   state=rrserver_audio_routing_current();
   assert(!state.remote_rx && state.serial_rx);
   assert(!rrserver_audio_routing_apply(
      "[audio-routing]\nversion=1\nrig.rx -> remote.rx=true\n"
      "rig.rx -> serial.rx=true\nrig.rx -> rig.tx=true\n"));
   state=rrserver_audio_routing_current();
   assert(!state.remote_rx && state.serial_rx);
   assert(!rrserver_audio_routing_apply("[audio-routing]\nversion=2\n"
      "rig.rx -> remote.rx=true\nrig.rx -> serial.rx=true\n"));
   assert(!rrserver_audio_routing_apply("[audio-routing]\nversion=1\n"
      "rig.rx -> remote.rx=true\nrig.rx -> serial.rx=maybe\n"));
   assert(rrserver_audio_routing_apply(rrserver_audio_routing_default()));
   puts("PASS: server audio route validation, atomic RX edge apply, TX rejection");
   return 0;
}
