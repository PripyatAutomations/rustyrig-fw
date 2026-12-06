// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSDRMGR_H
#define RRSDRMGR_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct rr_sdr_session rr_sdr_session;
typedef enum { RR_SDR_WAITING, RR_SDR_READY, RR_SDR_TUNING, RR_SDR_ACTIVE, RR_SDR_FAILED } rr_sdr_state;
typedef void (*rr_sdr_pcm_cb)(void *, const int16_t *, size_t);
typedef void (*rr_sdr_reply_cb)(void *, const char *);
/* Owner-thread API. Callbacks must not free or reenter the session. */
rr_sdr_session *rr_sdr_connect(const char *path, rr_sdr_pcm_cb pcm, rr_sdr_reply_cb reply, void *user);
void rr_sdr_close(rr_sdr_session *s);
rr_sdr_state rr_sdr_status(const rr_sdr_session *s);
bool rr_sdr_tune(rr_sdr_session *s, uint32_t hz, const char *mode);
bool rr_sdr_stats(rr_sdr_session *s);
bool rr_sdr_poll(rr_sdr_session *s, unsigned budget);
#endif
