// SPDX-License-Identifier: GPL-2.0-only
#include <rrscript/timer.block.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
int main(void) {
   rr_timer_block_t timer;
   rr_timer_spec_t duration={.mode=RR_TIMER_DURATION,.interval_ms=90000};
   assert(rr_timer_block_init(&timer,&duration));
   assert(rr_timer_block_trigger(&timer,100));
   assert(rr_timer_block_poll(&timer,200,0,INT64_MIN).active);
   rr_timer_tick_t e=rr_timer_block_poll(&timer,90100,0,INT64_MIN);
   assert(e.stopped && !e.active);
   assert(!rr_timer_block_poll(&timer,90200,0,INT64_MIN).stopped);
   rr_timer_spec_t delay={.mode=RR_TIMER_DELAY,.interval_ms=5000};
   assert(rr_timer_block_init(&timer,&delay));
   assert(rr_timer_block_trigger(&timer,100));
   assert(!rr_timer_block_poll(&timer,5099,0,INT64_MIN).fired);
   assert(rr_timer_block_poll(&timer,5100,0,INT64_MIN).fired);
   assert(!rr_timer_block_poll(&timer,5101,0,INT64_MIN).fired);
   rr_timer_spec_t daily={.mode=RR_TIMER_DAILY,.seconds_of_day=3600};
   assert(rr_timer_block_init(&timer,&daily));
   assert(!rr_timer_block_poll(&timer,0,0,INT64_MIN).fired);
   assert(!rr_timer_block_poll(&timer,0,3599,INT64_MIN).fired);
   assert(rr_timer_block_poll(&timer,0,3600,INT64_MIN).fired);
   assert(!rr_timer_block_poll(&timer,0,4000,INT64_MIN).fired);
   assert(!rr_timer_block_poll(&timer,0,86400,INT64_MIN).fired);
   assert(rr_timer_block_poll(&timer,0,90000,INT64_MIN).fired);
   rr_timer_spec_t solar={.mode=RR_TIMER_DUSK,.offset_seconds=-900};
   assert(rr_timer_block_init(&timer,&solar));
   assert(!rr_timer_block_poll(&timer,0,100,INT64_MIN).fired);
   assert(!rr_timer_block_poll(&timer,0,100,2000).fired);
   assert(rr_timer_block_poll(&timer,0,1100,2000).fired);
   assert(!rr_timer_block_poll(&timer,0,1200,2000).fired);
   assert(rr_timer_block_poll(&timer,0,90000,91000).fired);
   rr_timer_block_cancel(&timer);
   puts("PASS: headless duration, delay, daily and solar timer blocks");
   return 0;
}
