// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <rrclient/room.voice.policy.h>
#include <rrclient/room.voice.codec.h>
#include <rrclient/room.voice.mix.h>

int main(void) {
   assert(rr_room_voice_eligible("#chat", false));
   assert(rr_room_voice_eligible("#help", false));
   assert(!rr_room_voice_eligible("#station-rig0", false));
   assert(!rr_room_voice_eligible("#station-sdr1", false));
   assert(!rr_room_voice_eligible("#sdr-deadbeef", false));
   assert(!rr_room_voice_eligible("#chat", true));
   assert(!rr_room_voice_eligible("invalid", false));
   char id[64], other[64];
   assert(rr_room_voice_node_id(id, "node0", "#chat"));
   assert(rr_room_voice_node_id(other, "node0", "#CHAT"));
   assert(!strcmp(id, other));
   assert(rr_room_voice_node_id(other, "node1", "#chat"));
   assert(strcmp(id, other));

   const char *clients[] = {"pc16 opus g722", "opus g722 pc16"};
   unsigned budgets[] = {512, 512};
   const rr_room_voice_codec_t *choice =
      rr_room_voice_choose("pc16 opus g722", clients, budgets, 2);
   assert(choice && !strcmp(choice->id, "pc16"));
   budgets[1] = 96;
   choice = rr_room_voice_choose("pc16 opus g722", clients, budgets, 2);
   assert(choice && !strcmp(choice->id, "opus"));
   const char *downgrade[] = {"pc16 opus g722", "g722"};
   budgets[1] = 128;
   choice = rr_room_voice_choose("pc16 opus g722", downgrade, budgets, 2);
   assert(choice && !strcmp(choice->id, "g722"));
   budgets[1] = 32;
   assert(!rr_room_voice_choose("pc16 opus g722", downgrade, budgets, 2));
   assert(rr_room_voice_codec_has("opus g722 pc16", "g722"));
   assert(!rr_room_voice_codec_has("opus", "pc16"));

   int16_t alice[RR_ROOM_VOICE_SAMPLES] = {0};
   int16_t bob[RR_ROOM_VOICE_SAMPLES] = {0};
   int32_t sum[RR_ROOM_VOICE_SAMPLES] = {0};
   uint8_t output[RR_ROOM_VOICE_SAMPLES * 2];
   alice[0] = 30000;
   bob[0] = 30000;
   alice[1] = -1000;
   bob[1] = 250;
   rr_room_voice_mix_accumulate(sum, alice);
   rr_room_voice_mix_accumulate(sum, bob);
   rr_room_voice_mix_render(output, sum, NULL);
   assert(output[0] == 0xff && output[1] == 0x7f);
   rr_room_voice_mix_render(output, sum, alice);
   assert(output[0] == (uint8_t)30000 && output[1] == (uint8_t)(30000 >> 8));
   assert(output[2] == (uint8_t)250 && output[3] == 0);
   rr_room_voice_mix_render(output, sum, bob);
   assert(output[0] == (uint8_t)30000);
   assert(output[2] == (uint8_t)-1000 && output[3] == (uint8_t)((uint16_t)-1000 >> 8));
   return 0;
}
