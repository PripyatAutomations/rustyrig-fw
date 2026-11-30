// SPDX-License-Identifier: GPL-2.0-only
#include <rrscript/timer.block.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
/* Floor division for Unix dates before 1970, without libc timezone state. */
static int64_t day_number(int64_t seconds) {
   int64_t day=seconds/86400;
   if(seconds<0 && seconds%86400) { day--; }
   return day;
}
bool rr_timer_block_init(rr_timer_block_t *timer,const rr_timer_spec_t *spec) {
   if(!timer || !spec || spec->mode>RR_TIMER_DUSK ||
      spec->seconds_of_day<0 || spec->seconds_of_day>=86400 ||
      spec->utc_offset_seconds < -86400 ||
      spec->utc_offset_seconds > 86400 ||
      spec->offset_seconds < -86400 || spec->offset_seconds>86400) {
      return false;
   }
   if((spec->mode==RR_TIMER_DURATION || spec->mode==RR_TIMER_DELAY) &&
      !spec->interval_ms) { return false; }
   memset(timer,0,sizeof(*timer));
   timer->spec=*spec;
   timer->last_day=INT64_MIN;
   timer->last_solar_event=INT64_MIN;
   return true;
}
bool rr_timer_block_trigger(rr_timer_block_t *timer,uint64_t mono_ms) {
   if(!timer || (timer->spec.mode!=RR_TIMER_DURATION &&
                 timer->spec.mode!=RR_TIMER_DELAY) ||
      UINT64_MAX-mono_ms<timer->spec.interval_ms) { return false; }
   timer->deadline_ms=mono_ms+timer->spec.interval_ms;
   timer->armed=true;
   timer->active=timer->spec.mode==RR_TIMER_DURATION;
   return true;
}
void rr_timer_block_cancel(rr_timer_block_t *timer) {
   if(!timer) { return; }
   timer->armed=false;
   timer->active=false;
}
rr_timer_tick_t rr_timer_block_poll(rr_timer_block_t *timer,
   uint64_t mono_ms,int64_t unix_seconds,int64_t solar_event_unix_seconds) {
   rr_timer_tick_t result={0};
   if(!timer) { return result; }
   switch(timer->spec.mode) {
   case RR_TIMER_DURATION:
      if(timer->armed && mono_ms>=timer->deadline_ms) {
         timer->armed=false;
         timer->active=false;
         result.stopped=true;
      }
      result.active=timer->active;
      break;
   case RR_TIMER_DELAY:
      if(timer->armed && mono_ms>=timer->deadline_ms) {
         timer->armed=false;
         result.fired=true;
      }
      break;
   case RR_TIMER_DAILY: {
      int64_t local=unix_seconds+timer->spec.utc_offset_seconds;
      int64_t day=day_number(local);
      int64_t seconds_in_day=local-day*86400;
      /* Don't fire immediately upon start if already past today's time. */
      if(timer->last_day==INT64_MIN) {
         timer->last_day=day;
         break;
      }
      if(day!=timer->last_day) {
         timer->last_day=day;
         if(seconds_in_day>=timer->spec.seconds_of_day) {
            result.fired=true;
         }
      } else if(seconds_in_day>=timer->spec.seconds_of_day &&
                timer->armed) {
         result.fired=true;
         timer->armed=false;
      }
      if(seconds_in_day<timer->spec.seconds_of_day) {
         timer->armed=true;
      }
      break;
   }
   case RR_TIMER_DAWN:
   case RR_TIMER_DUSK:
      /* Host must supply the next calculated solar event, or INT64_MIN
       * when location/event is unavailable. No fabricated sunrise time. */
      if(solar_event_unix_seconds!=INT64_MIN &&
         solar_event_unix_seconds!=timer->last_solar_event &&
         unix_seconds>=solar_event_unix_seconds+timer->spec.offset_seconds) {
         timer->last_solar_event=solar_event_unix_seconds;
         result.fired=true;
      }
      break;
   }
   return result;
}
