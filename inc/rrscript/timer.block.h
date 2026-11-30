// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSCRIPT_TIMER_BLOCK_H
#define RRSCRIPT_TIMER_BLOCK_H
#include <stdbool.h>
#include <stdint.h>
/* Host-neutral control-graph timer. No GTK, server state, PTT or device IO.
 * Supply monotonic milliseconds for relative timers and Unix seconds for
 * calendar triggers. Event consumers must authorize any hardware action. */
typedef enum {
   RR_TIMER_DURATION, RR_TIMER_DELAY, RR_TIMER_DAILY,
   RR_TIMER_DAWN, RR_TIMER_DUSK
} rr_timer_mode_t;
typedef struct {
   rr_timer_mode_t mode;
   uint64_t interval_ms;       /* duration/delay; days/hours/minutes/seconds */
   int seconds_of_day;         /* daily trigger, 0..86399 local */
   int utc_offset_seconds;     /* fixed UTC offset for daily mode */
   int offset_seconds;         /* dawn/dusk relative to supplied event */
} rr_timer_spec_t;
typedef struct {
   rr_timer_spec_t spec;
   uint64_t deadline_ms;
   int64_t last_day;
   int64_t last_solar_event;
   bool armed,active;
} rr_timer_block_t;
typedef struct {
   bool fired;                 /* one-tick trigger pulse */
   bool stopped;               /* duration finished */
   bool active;                /* sustained duration output */
} rr_timer_tick_t;
bool rr_timer_block_init(rr_timer_block_t *timer,const rr_timer_spec_t *spec);
bool rr_timer_block_trigger(rr_timer_block_t *timer,uint64_t mono_ms);
void rr_timer_block_cancel(rr_timer_block_t *timer);
rr_timer_tick_t rr_timer_block_poll(rr_timer_block_t *timer,
   uint64_t mono_ms,int64_t unix_seconds,int64_t solar_event_unix_seconds);
#endif
