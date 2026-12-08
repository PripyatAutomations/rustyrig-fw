// SPDX-License-Identifier: GPL-2.0-only
/* Host-local, configured GPIO block leases; never expose /dev paths over wire. */
#include <rrgpio/host.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#define MAX_GPIO_BLOCKS 64u
typedef struct {
   char id[64], path[RRGPIO_PATH_MAX];
   unsigned offset;
   bool output, active_low, safe;
   rrgpio_line *lease;
} block;
static const rrgpio_host_driver *driver;
static block blocks[MAX_GPIO_BLOCKS];
static size_t count;

static bool valid_id(const char *s) {
   if (!s || !*s || strlen(s) >= sizeof(blocks[0].id)) return false;
   if (!isalpha((unsigned char)*s) && *s != '_') return false;
   for (; *s; s++)
      if (!isalnum((unsigned char)*s) && *s != '_' && *s != '-') return false;
   return true;
}
static block *lookup(const char *id) {
   if (!id) return NULL;
   for (size_t i=0;i<count;i++) if (!strcmp(blocks[i].id,id)) return &blocks[i];
   return NULL;
}
bool rrgpio_host_register(const rrgpio_host_driver *api) {
   if (!api || api->abi != RRGPIO_PROVIDER_ABI || !api->chip || !api->line ||
       !api->claim || !api->read || !api->write || !api->release || !api->destroy ||
       driver) { errno=EINVAL; return false; }
   driver=api;
   return true;
}
void rrgpio_host_close(void) {
   if (!driver) return;
   for (size_t i=count;i>0;i--) {
      block *b=&blocks[i-1];
      if (b->lease) {
         /* Never claim the line is safe if restoration failed. */
         if (!driver->release(b->lease)) {
            fprintf(stderr,"gpio: failed safe release for %s (%s:%u): %s\n",
                    b->id,b->path,b->offset,strerror(errno));
         }
         driver->destroy(b->lease);
         b->lease=NULL;
      }
   }
   memset(blocks,0,sizeof(blocks));
   count=0;
}
void rrgpio_host_unregister(const rrgpio_host_driver *api) {
   if (api != driver) return;
   rrgpio_host_close();
   driver=NULL;
}
bool rrgpio_host_available(void) { return driver!=NULL; }
bool rrgpio_host_chip(unsigned i,rrgpio_chip_info *out) {
   if (!driver) { errno=ENOTSUP; return false; }
   return driver->chip(i,out);
}
bool rrgpio_host_line(const char *path,unsigned offset,rrgpio_line_info *out) {
   if (!driver) { errno=ENOTSUP; return false; }
   return driver->line(path,offset,out);
}
rrgpio_line *rrgpio_host_claim_line(const char *chip,unsigned offset,bool output,
                                   bool active_low,bool safe,const char *consumer) {
   if (!driver) { errno=ENOTSUP; return NULL; }
   return driver->claim(chip,offset,output,active_low,safe,consumer);
}
int rrgpio_host_read_line(const rrgpio_line *line) {
   if (!driver) { errno=ENOTSUP; return -1; }
   return driver->read(line);
}
bool rrgpio_host_write_line(rrgpio_line *line,bool value) {
   if (!driver) { errno=ENOTSUP; return false; }
   return driver->write(line,value);
}
bool rrgpio_host_release_line(rrgpio_line *line) {
   if (!driver) { errno=ENOTSUP; return false; }
   return driver->release(line);
}
void rrgpio_host_destroy_line(rrgpio_line *line) {
   if (driver) driver->destroy(line);
}
bool rrgpio_host_configure(const char *id,const char *chip,unsigned offset,
                           bool output,bool active_low,bool safe) {
   if (!driver) { errno=ENOTSUP; return false; }
   if (!valid_id(id) || !chip || strlen(chip)>=RRGPIO_PATH_MAX ||
       lookup(id) || count>=MAX_GPIO_BLOCKS) { errno=EINVAL; return false; }
   for (size_t i=0;i<count;i++)
      if (!strcmp(blocks[i].path,chip) && blocks[i].offset==offset) {
         errno=EBUSY; return false;
      }
   rrgpio_line_info info;
   if (!driver->line(chip,offset,&info)) return false;
   if (info.used) { errno=EBUSY; return false; }
   rrgpio_line *lease=driver->claim(chip,offset,output,active_low,safe,"rustyrig-gpio");
   if (!lease) return false;
   block *b=&blocks[count++];
   snprintf(b->id,sizeof(b->id),"%s",id);
   snprintf(b->path,sizeof(b->path),"%s",chip);
   b->offset=offset; b->output=output; b->active_low=active_low;
   b->safe=safe; b->lease=lease;
   return true;
}
bool rrgpio_host_remove(const char *id) {
   if (!driver || !lookup(id)) { errno=ENOENT; return false; }
   size_t i=(size_t)(lookup(id)-blocks);
   if (blocks[i].lease) {
      if (!driver->release(blocks[i].lease)) return false;
      driver->destroy(blocks[i].lease);
   }
   memmove(&blocks[i],&blocks[i+1],(count-i-1)*sizeof(block));
   memset(&blocks[--count],0,sizeof(block));
   return true;
}
int rrgpio_host_get(const char *id) {
   block *b=lookup(id);
   if (!driver || !b || !b->lease) { errno=ENOENT; return -1; }
   return driver->read(b->lease);
}
bool rrgpio_host_set(const char *id,bool value) {
   block *b=lookup(id);
   if (!driver || !b || !b->lease || !b->output) { errno=EPERM; return false; }
   return driver->write(b->lease,value);
}
size_t rrgpio_host_count(void) { return count; }
const char *rrgpio_host_id(size_t index) { return index<count?blocks[index].id:NULL; }
