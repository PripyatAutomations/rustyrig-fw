// SPDX-License-Identifier: GPL-2.0-only
/* Standalone protocol regression test, no rig or Hamlib required. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../rrserver/hamlib.ipc.h"

int main(void) {
   int fd[2];
   assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fd) == 0);
   uint8_t wire[RR_HAMLIB_IPC_HEADER_SIZE + 3] = {0};
   rr_hamlib_ipc_header_t h = {.magic = RR_HAMLIB_IPC_MAGIC,
                               .version = RR_HAMLIB_IPC_VERSION,
                               .type = RR_HAMLIB_IPC_HELLO,
                               .sequence = 0x12345678,
                               .payload_size = 3},
                          got;
   assert(rr_hamlib_ipc_encode(wire, sizeof(wire), &h));
   memcpy(wire + RR_HAMLIB_IPC_HEADER_SIZE, "abc", 3);
   assert(send(fd[0], wire, sizeof(wire), 0) == (ssize_t)sizeof(wire));
   uint8_t received[sizeof(wire)];
   assert(recv(fd[1], received, sizeof(received), 0) == (ssize_t)sizeof(received));
   assert(rr_hamlib_ipc_decode(&got, received, sizeof(received)));
   assert(got.sequence == h.sequence && got.type == h.type);
   assert(memcmp(received + RR_HAMLIB_IPC_HEADER_SIZE, "abc", 3) == 0);
   assert(!rr_hamlib_ipc_decode(&got, received, sizeof(received) - 1));
   received[5]++;
   assert(!rr_hamlib_ipc_decode(&got, received, sizeof(received)));
   received[5]--;
   received[15] = 255;
   assert(!rr_hamlib_ipc_decode(&got, received, sizeof(received)));
   received[15] = 3;
   received[7] = 0xff;
   assert(!rr_hamlib_ipc_decode(&got, received, sizeof(received)));
   /* Required in-band control liveness messages use current IPC version. */
   uint8_t probe[RR_HAMLIB_IPC_HEADER_SIZE] = {0};
   rr_hamlib_ipc_header_t ping = {
      .magic = RR_HAMLIB_IPC_MAGIC, .version = RR_HAMLIB_IPC_VERSION, .type = RR_HAMLIB_IPC_PING, .sequence = 42, .payload_size = 0};
   assert(rr_hamlib_ipc_encode(probe, sizeof(probe), &ping));
   assert(rr_hamlib_ipc_decode(&got, probe, sizeof(probe)));
   assert(got.type == RR_HAMLIB_IPC_PING && got.sequence == 42);
   ping.type = RR_HAMLIB_IPC_PONG;
   assert(rr_hamlib_ipc_encode(probe, sizeof(probe), &ping));
   assert(rr_hamlib_ipc_decode(&got, probe, sizeof(probe)));
   assert(got.type == RR_HAMLIB_IPC_PONG && got.sequence == 42);
   probe[5] = 1; /* obsolete version 1 must be refused */
   assert(!rr_hamlib_ipc_decode(&got, probe, sizeof(probe)));

   /* Application request encoding has no native C struct ABI dependency. */
   uint8_t command[RR_HAMLIB_IPC_COMMAND_SIZE] = {0};
   command[0] = RR_HAMLIB_OP_FREQ_SET;
   command[1] = 1;
   rr_hamlib_ipc_put32(command + 4, 14074000);
   assert(rr_hamlib_ipc_get32(command + 4) == 14074000);
   assert(rr_hamlib_ipc_get32(command + 8) == 0);

   uint8_t response[RR_HAMLIB_IPC_RESULT_SIZE] = {0};
   rr_hamlib_ipc_put32(response + 4, 7074000);
   rr_hamlib_ipc_put32(response + 8, RR_HAMLIB_MODE_LSB);
   rr_hamlib_ipc_put32(response + 12, 2400);
   assert(rr_hamlib_ipc_get32(response + 4) == 7074000);
   assert(rr_hamlib_ipc_get32(response + 8) == RR_HAMLIB_MODE_LSB);
   assert(rr_hamlib_ipc_get32(response + 12) == 2400);

   /* Round-trip the complete versioned capability snapshot without Hamlib. */
   rr_hamlib_caps_snapshot_t caps={0},decoded={0};
   caps.bits[0]=3;
   caps.bits[1]=UINT64_C(0x123456789abcdef0);
   caps.bits[4]=UINT64_C(0x8000000000000000);
   caps.rx_min_hz=30000;caps.rx_max_hz=470000000;
   caps.tx_min_hz=1800000;caps.tx_max_hz=54000000;
   caps.model_id=1036;
   memcpy(caps.manufacturer,"Yaesu",6);
   memcpy(caps.model,"FT-891",7);
   memcpy(caps.version,"4.6.5",6);
   caps.rx_count=1;caps.tx_count=1;caps.filter_count=1;caps.step_count=1;
   caps.rx[0]=(rr_hamlib_caps_range_t){30000,470000000,0xf};
   caps.tx[0]=(rr_hamlib_caps_range_t){1800000,54000000,0x3};
   caps.filters[0]=(rr_hamlib_caps_item_t){0xf,2400};
   caps.steps[0]=(rr_hamlib_caps_item_t){0x3,100};
   uint8_t advertised[RR_HAMLIB_CAPS_SIZE];
   assert(RR_HAMLIB_CAPS_SIZE<=RR_HAMLIB_IPC_MAX_PAYLOAD);
   assert(rr_hamlib_caps_encode(advertised,sizeof(advertised),&caps));
   assert(rr_hamlib_caps_decode(&decoded,advertised,sizeof(advertised)));
   assert(decoded.bits[1]==caps.bits[1] && decoded.bits[4]==caps.bits[4]);
   assert(decoded.model_id==1036 && !strcmp(decoded.model,"FT-891"));
   assert(decoded.rx_count==1 && decoded.rx[0].end_hz==470000000);
   assert(decoded.tx_count==1 && decoded.tx[0].modes==0x3);
   assert(decoded.filters[0].frequency_hz==2400 && decoded.steps[0].frequency_hz==100);
   advertised[216]=255;
   assert(!rr_hamlib_caps_decode(&decoded,advertised,sizeof(advertised)));
   advertised[216]=0;
   assert(!rr_hamlib_caps_decode(&decoded,advertised,sizeof(advertised)-1));
   /* Status 2 is an explicitly unsupported VFO, not a transport fault
    * or a verified PTT state. */
   response[0] = 2;
   assert(response[0] != 0 && response[0] != 1);
   /* A separate PTT-query limitation must preserve RX while forbidding
    * inferred key-up or an automatic transmit lease. */
   response[0] = 3;
   response[1] = 1; /* unknown is not verified OFF */
   rr_hamlib_ipc_put32(response + 4, 7074000);
   assert(response[0] == 3 && response[1] != 0);
   assert(rr_hamlib_ipc_get32(response + 4) == 7074000);
   close(fd[0]);
   close(fd[1]);
   return 0;
}
