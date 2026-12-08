// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_HAMLIB_IPC_H
#define RRSERVER_HAMLIB_IPC_H

/* Private, per-rig AF_UNIX/SOCK_SEQPACKET protocol. Never expose over TCP.
 * Version changes are incompatible: refuse unknown versions or message types.
 * A socketpair must be created by rrserver before spawning rrhamlib; neither
 * side may accept connections from unrelated processes.
 *
 * This wire protocol does not grant permission to TX by itself.
 * An explicit server opt-in, normal authorization/interlocks and a live
 * independently expiring worker lease are required for PTT_ON.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define RR_HAMLIB_IPC_MAGIC UINT32_C(0x5252484c) /* RRHL */
#define RR_HAMLIB_IPC_VERSION UINT16_C(4)
#define RR_HAMLIB_IPC_MAX_PAYLOAD 4096u

typedef enum {
   RR_HAMLIB_IPC_HELLO = 1,
   RR_HAMLIB_IPC_HELLO_ACK,
   RR_HAMLIB_IPC_REQUEST,
   RR_HAMLIB_IPC_REPLY,
   RR_HAMLIB_IPC_OBSERVATION,
   RR_HAMLIB_IPC_LOG,
   RR_HAMLIB_IPC_RELEASE,
   RR_HAMLIB_IPC_RELEASE_RESULT,
   RR_HAMLIB_IPC_HEARTBEAT,
   RR_HAMLIB_IPC_LEASE_RENEW,
   RR_HAMLIB_IPC_LEASE_EXPIRED,
   RR_HAMLIB_IPC_PING,
   RR_HAMLIB_IPC_PONG
} rr_hamlib_ipc_type_t;

/* Not an on-wire C struct. Encode every field explicitly in network byte
 * order, with no padding; subsequent payload bytes are length bounded.
 * The sequence number correlates responses and prevents stale completions.
 */
/* Fixed-length command payload (12 bytes) and response (16 bytes). VFO
 * indices 0/1 address A/B. All integers are big-endian; no ABI structs on
 * wire. Status 0=success; 1=error/unknown; 2=VFO unsupported.
 * TX_ON requires an independently expiring worker-owned lease. The
 * release path is always available, including when TX is disabled.
 */
enum rr_hamlib_ipc_operation {
   RR_HAMLIB_OP_POLL = 1,
   RR_HAMLIB_OP_FREQ_SET,
   RR_HAMLIB_OP_MODE_SET,
   RR_HAMLIB_OP_WIDTH_SET,
   RR_HAMLIB_OP_POWER_SET,
   RR_HAMLIB_OP_SPLIT_SET,
   RR_HAMLIB_OP_SWAP,
   RR_HAMLIB_OP_PTT_ON
};
enum rr_hamlib_ipc_mode {
   RR_HAMLIB_MODE_NONE,
   RR_HAMLIB_MODE_CW,
   RR_HAMLIB_MODE_AM,
   RR_HAMLIB_MODE_LSB,
   RR_HAMLIB_MODE_USB,
   RR_HAMLIB_MODE_FM,
   RR_HAMLIB_MODE_PKTUSB,
   RR_HAMLIB_MODE_PKTLSB
};
#define RR_HAMLIB_IPC_COMMAND_SIZE 12u
#define RR_HAMLIB_IPC_RESULT_SIZE 16u

#define RR_HAMLIB_IPC_HEADER_SIZE 20u
typedef struct {
   uint32_t magic;
   uint16_t version;
   uint16_t type;
   uint32_t sequence;
   uint32_t payload_size;
   uint32_t flags;
} rr_hamlib_ipc_header_t;

static inline bool rr_hamlib_ipc_valid(const rr_hamlib_ipc_header_t *h) {
   return h && h->magic == RR_HAMLIB_IPC_MAGIC && h->version == RR_HAMLIB_IPC_VERSION && h->type >= RR_HAMLIB_IPC_HELLO && h->type <= RR_HAMLIB_IPC_PONG &&
          h->payload_size <= RR_HAMLIB_IPC_MAX_PAYLOAD && h->flags == 0;
}

static inline void rr_hamlib_ipc_put16(uint8_t *p, uint16_t v) {
   p[0] = (uint8_t)(v >> 8);
   p[1] = (uint8_t)v;
}
static inline void rr_hamlib_ipc_put32(uint8_t *p, uint32_t v) {
   p[0] = (uint8_t)(v >> 24);
   p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >> 8);
   p[3] = (uint8_t)v;
}
static inline uint16_t rr_hamlib_ipc_get16(const uint8_t *p) {
   return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}
static inline uint32_t rr_hamlib_ipc_get32(const uint8_t *p) {
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
/* Private HELLO payload: versioned bounded snapshot, no native structs or
 * pointer values on the wire. All scalar fields are big-endian.
 * Capability masks are descriptive only, never grants for TX/control.
 *
 * Bits: 0 vfos, 1 modes, 2/3 functions get/set, 4/5 levels get/set,
 * 6/7 parameters get/set, 8 VFO operations, 9 scan operations,
 * 10 direct-VFO targeting. Ranges are aggregate Hz bounds, NOT per-band
 * transmit authorization. The full range/filter tables can be added as
 * separately versioned records later.
 */
#define RR_HAMLIB_CAPS_FIELDS 11u
#define RR_HAMLIB_CAPS_RANGES 30u
#define RR_HAMLIB_CAPS_FILTERS 32u
#define RR_HAMLIB_CAPS_STEPS 32u
#define RR_HAMLIB_CAPS_SIZE (224u + 2u*RR_HAMLIB_CAPS_RANGES*24u + (RR_HAMLIB_CAPS_FILTERS+RR_HAMLIB_CAPS_STEPS)*16u)
#if RR_HAMLIB_CAPS_SIZE > RR_HAMLIB_IPC_MAX_PAYLOAD
#error Hamlib capabilities exceed private IPC payload limit
#endif
typedef struct { uint64_t start_hz,end_hz,modes; } rr_hamlib_caps_range_t;
typedef struct { uint64_t modes,frequency_hz; } rr_hamlib_caps_item_t;
typedef struct rr_hamlib_caps_snapshot {
   uint64_t bits[RR_HAMLIB_CAPS_FIELDS];
   uint64_t rx_min_hz,rx_max_hz,tx_min_hz,tx_max_hz;
   char manufacturer[32],model[32],version[24];
   uint32_t model_id,flags;
   uint16_t rx_count,tx_count,filter_count,step_count;
   rr_hamlib_caps_range_t rx[RR_HAMLIB_CAPS_RANGES],tx[RR_HAMLIB_CAPS_RANGES];
   rr_hamlib_caps_item_t filters[RR_HAMLIB_CAPS_FILTERS],steps[RR_HAMLIB_CAPS_STEPS];
} rr_hamlib_caps_snapshot_t;
static inline void rr_hamlib_ipc_put64(uint8_t *p,uint64_t v) {
   rr_hamlib_ipc_put32(p,(uint32_t)(v>>32));
   rr_hamlib_ipc_put32(p+4,(uint32_t)v);
}
static inline uint64_t rr_hamlib_ipc_get64(const uint8_t *p) {
   return ((uint64_t)rr_hamlib_ipc_get32(p)<<32)|rr_hamlib_ipc_get32(p+4);
}
static inline bool rr_hamlib_caps_encode(uint8_t *out,size_t size,const rr_hamlib_caps_snapshot_t *c) {
   if (!out || size<RR_HAMLIB_CAPS_SIZE || !c) return false;
   for (unsigned i=0;i<RR_HAMLIB_CAPS_FIELDS;i++) rr_hamlib_ipc_put64(out+i*8,c->bits[i]);
   rr_hamlib_ipc_put64(out+88,c->rx_min_hz);
   rr_hamlib_ipc_put64(out+96,c->rx_max_hz);
   rr_hamlib_ipc_put64(out+104,c->tx_min_hz);
   rr_hamlib_ipc_put64(out+112,c->tx_max_hz);
   memcpy(out+120,c->manufacturer,32);
   memcpy(out+152,c->model,32);
   memcpy(out+184,c->version,24);
   rr_hamlib_ipc_put32(out+208,c->model_id);
   rr_hamlib_ipc_put32(out+212,c->flags);
   if (c->rx_count>RR_HAMLIB_CAPS_RANGES||c->tx_count>RR_HAMLIB_CAPS_RANGES||
       c->filter_count>RR_HAMLIB_CAPS_FILTERS||c->step_count>RR_HAMLIB_CAPS_STEPS) return false;
   rr_hamlib_ipc_put16(out+216,c->rx_count);
   rr_hamlib_ipc_put16(out+218,c->tx_count);
   rr_hamlib_ipc_put16(out+220,c->filter_count);
   rr_hamlib_ipc_put16(out+222,c->step_count);
   size_t off=224;
   for (unsigned i=0;i<RR_HAMLIB_CAPS_RANGES;i++,off+=24) {
      rr_hamlib_ipc_put64(out+off,c->rx[i].start_hz);
      rr_hamlib_ipc_put64(out+off+8,c->rx[i].end_hz);
      rr_hamlib_ipc_put64(out+off+16,c->rx[i].modes);
   }
   for (unsigned i=0;i<RR_HAMLIB_CAPS_RANGES;i++,off+=24) {
      rr_hamlib_ipc_put64(out+off,c->tx[i].start_hz);
      rr_hamlib_ipc_put64(out+off+8,c->tx[i].end_hz);
      rr_hamlib_ipc_put64(out+off+16,c->tx[i].modes);
   }
   for (unsigned i=0;i<RR_HAMLIB_CAPS_FILTERS;i++,off+=16) {
      rr_hamlib_ipc_put64(out+off,c->filters[i].modes);
      rr_hamlib_ipc_put64(out+off+8,c->filters[i].frequency_hz);
   }
   for (unsigned i=0;i<RR_HAMLIB_CAPS_STEPS;i++,off+=16) {
      rr_hamlib_ipc_put64(out+off,c->steps[i].modes);
      rr_hamlib_ipc_put64(out+off+8,c->steps[i].frequency_hz);
   }
   return off==RR_HAMLIB_CAPS_SIZE;
}
static inline bool rr_hamlib_caps_decode(rr_hamlib_caps_snapshot_t *c,const uint8_t *in,size_t size) {
   if (!c || !in || size!=RR_HAMLIB_CAPS_SIZE) return false;
   memset(c,0,sizeof(*c));
   for (unsigned i=0;i<RR_HAMLIB_CAPS_FIELDS;i++) c->bits[i]=rr_hamlib_ipc_get64(in+i*8);
   c->rx_min_hz=rr_hamlib_ipc_get64(in+88);
   c->rx_max_hz=rr_hamlib_ipc_get64(in+96);
   c->tx_min_hz=rr_hamlib_ipc_get64(in+104);
   c->tx_max_hz=rr_hamlib_ipc_get64(in+112);
   memcpy(c->manufacturer,in+120,32);
   memcpy(c->model,in+152,32);
   memcpy(c->version,in+184,24);
   if (!memchr(c->manufacturer,0,32)||!memchr(c->model,0,32)||!memchr(c->version,0,24)) return false;
   c->model_id=rr_hamlib_ipc_get32(in+208);
   c->flags=rr_hamlib_ipc_get32(in+212);
   c->rx_count=rr_hamlib_ipc_get16(in+216);
   c->tx_count=rr_hamlib_ipc_get16(in+218);
   c->filter_count=rr_hamlib_ipc_get16(in+220);
   c->step_count=rr_hamlib_ipc_get16(in+222);
   if (c->rx_count>RR_HAMLIB_CAPS_RANGES||c->tx_count>RR_HAMLIB_CAPS_RANGES||
       c->filter_count>RR_HAMLIB_CAPS_FILTERS||c->step_count>RR_HAMLIB_CAPS_STEPS) return false;
   size_t off=224;
   for (unsigned i=0;i<RR_HAMLIB_CAPS_RANGES;i++,off+=24) {
      c->rx[i].start_hz=rr_hamlib_ipc_get64(in+off);
      c->rx[i].end_hz=rr_hamlib_ipc_get64(in+off+8);
      c->rx[i].modes=rr_hamlib_ipc_get64(in+off+16);
   }
   for (unsigned i=0;i<RR_HAMLIB_CAPS_RANGES;i++,off+=24) {
      c->tx[i].start_hz=rr_hamlib_ipc_get64(in+off);
      c->tx[i].end_hz=rr_hamlib_ipc_get64(in+off+8);
      c->tx[i].modes=rr_hamlib_ipc_get64(in+off+16);
   }
   for (unsigned i=0;i<RR_HAMLIB_CAPS_FILTERS;i++,off+=16) {
      c->filters[i].modes=rr_hamlib_ipc_get64(in+off);
      c->filters[i].frequency_hz=rr_hamlib_ipc_get64(in+off+8);
   }
   for (unsigned i=0;i<RR_HAMLIB_CAPS_STEPS;i++,off+=16) {
      c->steps[i].modes=rr_hamlib_ipc_get64(in+off);
      c->steps[i].frequency_hz=rr_hamlib_ipc_get64(in+off+8);
   }
   return off==RR_HAMLIB_CAPS_SIZE;
}
static inline bool rr_hamlib_ipc_encode(uint8_t *dst, size_t size, const rr_hamlib_ipc_header_t *h) {
   if (!dst || size < RR_HAMLIB_IPC_HEADER_SIZE || !rr_hamlib_ipc_valid(h)) {
      return false;
   }
   rr_hamlib_ipc_put32(dst, h->magic);
   rr_hamlib_ipc_put16(dst + 4, h->version);
   rr_hamlib_ipc_put16(dst + 6, h->type);
   rr_hamlib_ipc_put32(dst + 8, h->sequence);
   rr_hamlib_ipc_put32(dst + 12, h->payload_size);
   rr_hamlib_ipc_put32(dst + 16, h->flags);
   return true;
}
static inline bool rr_hamlib_ipc_decode(rr_hamlib_ipc_header_t *h, const uint8_t *src, size_t size) {
   if (!h || !src || size < RR_HAMLIB_IPC_HEADER_SIZE) {
      return false;
   }
   rr_hamlib_ipc_header_t parsed = {
      .magic = rr_hamlib_ipc_get32(src),
      .version = rr_hamlib_ipc_get16(src + 4),
      .type = rr_hamlib_ipc_get16(src + 6),
      .sequence = rr_hamlib_ipc_get32(src + 8),
      .payload_size = rr_hamlib_ipc_get32(src + 12),
      .flags = rr_hamlib_ipc_get32(src + 16),
   };
   if (!rr_hamlib_ipc_valid(&parsed) || size != RR_HAMLIB_IPC_HEADER_SIZE + parsed.payload_size) {
      return false;
   }
   *h = parsed;
   return true;
}
#endif
