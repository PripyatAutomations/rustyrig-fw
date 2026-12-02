// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <rrclient/rrr.uri.h>
int main(void) {
   assert(rrclient_rrr_validate("rrr://tune-in/mode=lsb/freq=7200/type=kiwisdr"));
   assert(rrclient_rrr_validate("rrr://tune-in?type=kiwi&hz=7200000&mode=CW"));
   assert(rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=14.074/mode=usb"));
   assert(rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=7200/mode=SAM"));
   assert(rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=7200/mode=CWN"));
   assert(rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=7200/mode=NNFM"));
   assert(!rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=7200/mode=FM"));
   assert(!rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=7200/freq=7100"));
   assert(!rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=7200/hz=7100000"));
   assert(!rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=-1"));
   assert(!rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=31000"));
   assert(!rrclient_rrr_validate("rrr://transmit/type=kiwisdr/freq=7200"));
   assert(!rrclient_rrr_validate("rrr://tune-in/type=rtl-sdr/freq=7200"));
   assert(!rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=7200/extra=1"));
   assert(!rrclient_rrr_validate("rrr://tune-in/type=kiwisdr/freq=7200#fragment"));
   assert(!rrclient_rrr_validate("https://tune-in/type=kiwisdr/freq=7200"));
   return 0;
}
