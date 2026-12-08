// SPDX-License-Identifier: GPL-2.0-only
/* No device files needed: exercise the in-process provider ABI boundary. */
#include <rrgpio/host.h>
#include <assert.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
static int claims, releases;
static bool chip(unsigned index,rrgpio_chip_info *out) {
   if (index) { errno=ENOENT; return false; }
   memset(out,0,sizeof(*out));
   strcpy(out->path,"/dev/gpiochip0");out->lines=4;
   return true;
}
static bool line(const char *path,unsigned off,rrgpio_line_info *out) {
   if (strcmp(path,"/dev/gpiochip0") || off>=4) { errno=ENOENT; return false; }
   memset(out,0,sizeof(*out));out->offset=off;return true;
}
static rrgpio_line *claim(const char *path,unsigned off,bool output,
                          bool active_low,bool safe,const char *consumer) {
   (void)output;(void)active_low;(void)safe;(void)consumer;
   if (strcmp(path,"/dev/gpiochip0") || off>=4) return NULL;
   claims++;
   return (rrgpio_line *)(void *)0x1;
}
static int read_line(const rrgpio_line *h) {return h?1:-1;}
static bool write_line(rrgpio_line *h,bool value) {return h && value;}
static bool release_line(rrgpio_line *h) { releases++;return h!=NULL; }
static void destroy_line(rrgpio_line *h) {(void)h;}
static const rrgpio_host_driver drv={RRGPIO_PROVIDER_ABI,chip,line,claim,
                                     read_line,write_line,release_line,destroy_line};
int main(void) {
   assert(!rrgpio_host_available());
   assert(!rrgpio_host_chip(0,NULL) && errno==ENOTSUP);
   rrgpio_host_driver invalid=drv;
   invalid.abi++;
   assert(!rrgpio_host_register(&invalid));
   assert(rrgpio_host_register(&drv));
   assert(!rrgpio_host_register(&drv));
   rrgpio_chip_info c;
   assert(rrgpio_host_chip(0,&c) && c.lines==4);
   rrgpio_line_info li;
   assert(rrgpio_host_line(c.path,2,&li) && li.offset==2);
   rrgpio_line *handle=rrgpio_host_claim_line(c.path,2,true,false,false,"test");
   assert(handle && claims==1);
   assert(rrgpio_host_read_line(handle)==1);
   assert(rrgpio_host_write_line(handle,true));
   assert(rrgpio_host_release_line(handle) && releases==1);
   rrgpio_host_destroy_line(handle);
   rrgpio_host_unregister(&invalid);
   assert(rrgpio_host_available());
   rrgpio_host_unregister(&drv);
   assert(!rrgpio_host_available());
   puts("PASS: server GPIO provider ABI and mock lease lifecycle");
   return 0;
}
