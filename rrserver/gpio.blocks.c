// SPDX-License-Identifier: GPL-2.0-only
/* Server-owned GPIO control blocks. SQLite stores configuration only; it
 * never persists asserted output states. A single worker serializes actual
 * libgpiod reads/writes; network and script callbacks enqueue operations. */
#include <rrserver/gpio.blocks.h>
#include <rrserver/gpio.private.h>
#include <rrserver/gpio.h>
#include <rrgpio/host.h>
#include <rrserver/cfg.rig.h>
#include <librustyaxe/core.h>
#include <glib.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_GPIO_BLOCKS 64u
#define GPIO_OWNER "srv-routing"
typedef struct {
   char name[64], id[72], chip[256], device_class[24];
   unsigned offset;
   bool output, active_low, safe;
   rr_hardware_device_t *device;
   gint value, observed, fault, pending;
} gpio_block_t;
typedef struct {
   gpio_block_t *block;
   bool write, value;
} gpio_job_t;

static GPtrArray *block_list;
static GThreadPool *worker_pool;
static guint poll_source;

static gpio_block_t *find_block(const char *name) {
   if (!block_list || !name) return NULL;
   for (guint i=0; i<block_list->len; i++) {
      gpio_block_t *b=g_ptr_array_index(block_list,i);
      if (!strcmp(name,b->name)) return b;
   }
   return NULL;
}
static gboolean gpio_name_valid(const char *name) {
   if (!name || !*name || strlen(name)>=64 ||
       !(g_ascii_isalpha(name[0]) || name[0]=='_')) return FALSE;
   for (const char *p=name; *p; p++)
      if (!(g_ascii_isalnum(*p) || *p=='_' || *p=='-')) return FALSE;
   return TRUE;
}
static gboolean sql_exec(sqlite3 *db,const char *sql) {
   if (!db) { errno=EINVAL; return FALSE; }
   if (sqlite3_exec(db,sql,NULL,NULL,NULL)!=SQLITE_OK) {
      Log(LOG_WARN,"hardware.gpio","GPIO configuration database: %s",sqlite3_errmsg(db));
      errno=EIO; return FALSE;
   }
   return TRUE;
}
static gboolean ensure_table(sqlite3 *db) {
   if (!sql_exec(db,"CREATE TABLE IF NOT EXISTS server_gpio_blocks("
         "name TEXT PRIMARY KEY, chip TEXT NOT NULL, offset INTEGER NOT NULL,"
         "device_class TEXT NOT NULL DEFAULT 'gpio',"
         "output INTEGER NOT NULL, active_low INTEGER NOT NULL, safe INTEGER NOT NULL)"))
      return FALSE;
   /* Upgrade the early provider-only schema without destroying configurations. */
   sqlite3_stmt *st=NULL;
   gboolean found=FALSE;
   if (sqlite3_prepare_v2(db,"PRAGMA table_info(server_gpio_blocks)",-1,&st,NULL)!=SQLITE_OK)
      return FALSE;
   while (sqlite3_step(st)==SQLITE_ROW)
      if (!g_strcmp0((const char *)sqlite3_column_text(st,1),"device_class")) found=TRUE;
   sqlite3_finalize(st);
   return found || sql_exec(db,"ALTER TABLE server_gpio_blocks ADD COLUMN device_class TEXT NOT NULL DEFAULT 'gpio'");
}
static gboolean valid_class(const char *name) {
   static const char *const names[]={"gpio","relay","led","transistor","mosfet","buzzer"};
   for (guint i=0;i<G_N_ELEMENTS(names);i++)
      if (!g_strcmp0(name,names[i])) return TRUE;
   return FALSE;
}
static bool online(const gpio_block_t *b) {
   return b && b->device && !strcmp(rr_hardware_owner(b->device),GPIO_OWNER);
}
static void worker_run(gpointer data,gpointer user) {
   (void)user;
   gpio_job_t *job=data;
   gpio_block_t *b=job->block;
   int value=-1, saved=0;
   if (job->write && !rr_gpio_write(b->device,job->value)) {
      saved=errno ? errno : EIO;
   } else {
      value=rr_gpio_read(b->device);
      if (value<0) saved=errno ? errno : EIO;
   }
   if (saved) {
      g_atomic_int_set(&b->fault,1);
      Log(LOG_WARN,"hardware.gpio","GPIO %s %s failed: %s",b->name,
          job->write?"write":"read",strerror(saved));
   } else {
      g_atomic_int_set(&b->value,value);
      g_atomic_int_set(&b->observed,1);
      g_atomic_int_set(&b->fault,0);
   }
   g_atomic_int_add(&b->pending,-1);
   g_free(job);
}
static bool queue(gpio_block_t *b,bool write,bool value) {
   if (!online(b) || (write && !b->output)) { errno=EPERM; return false; }
   if (g_atomic_int_get(&b->pending)>1) { errno=EAGAIN; return false; }
   if (!worker_pool) {
      GError *error=NULL;
      worker_pool=g_thread_pool_new(worker_run,NULL,1,FALSE,&error);
      if (!worker_pool) {
         Log(LOG_WARN,"hardware.gpio","Cannot start GPIO worker: %s",error?error->message:"unknown");
         g_clear_error(&error);
         errno=EIO;
         return false;
      }
   }
   gpio_job_t *job=g_new0(gpio_job_t,1);
   job->block=b;
   job->write=write;
   job->value=value;
   g_atomic_int_inc(&b->pending);
   GError *error=NULL;
   if (!g_thread_pool_push(worker_pool,job,&error)) {
      g_atomic_int_add(&b->pending,-1);
      Log(LOG_WARN,"hardware.gpio","Could not enqueue GPIO operation: %s",error?error->message:"unknown");
      g_clear_error(&error);
      g_free(job);
      errno=EIO;
      return false;
   }
   return true;
}
static gboolean poll_values(gpointer ignored) {
   (void)ignored;
   if (!block_list) return G_SOURCE_CONTINUE;
   for (guint i=0;i<block_list->len;i++) {
      gpio_block_t *b=g_ptr_array_index(block_list,i);
      if (online(b) && !g_atomic_int_get(&b->pending))
         (void)queue(b,false,false);
   }
   return G_SOURCE_CONTINUE;
}
static void drain_worker(void) {
   if (worker_pool) {
      g_thread_pool_free(worker_pool,FALSE,TRUE);
      worker_pool=NULL;
   }
}
static bool activate(rr_hardware_t *hardware,gpio_block_t *b) {
   if (!hardware || !rr_gpio_add_line(hardware,b->id,b->chip,b->offset,
                                      b->output,b->active_low,b->safe)) return false;
   b->device=rr_hardware_find(hardware,b->id);
   if (!b->device || !rr_hardware_claim(b->device,GPIO_OWNER)) {
      if (b->device) (void)rr_hardware_remove(hardware,b->id);
      b->device=NULL;
      return false;
   }
   /* Output starts at its configured safe level; no prior asserted level
    * is restored from SQLite or the routing document. */
   return true;
}
static gpio_block_t *new_block(const char *name,const char *chip,const char *device_class,unsigned offset,
                               bool output,bool active_low,bool safe) {
   gpio_block_t *b=g_new0(gpio_block_t,1);
   g_strlcpy(b->name,name,sizeof(b->name));
   g_snprintf(b->id,sizeof(b->id),"gpio:%s",name);
   g_strlcpy(b->chip,chip,sizeof(b->chip));
   g_strlcpy(b->device_class,device_class?device_class:"gpio",sizeof(b->device_class));
   b->offset=offset; b->output=output; b->active_low=active_low; b->safe=safe;
   g_atomic_int_set(&b->value,-1);
   return b;
}
static void prepare(void) {
   if (!block_list) block_list=g_ptr_array_new_with_free_func(g_free);
   if (!poll_source) poll_source=g_timeout_add_seconds(1,poll_values,NULL);
}
bool rr_gpio_blocks_restore(sqlite3 *db,rr_hardware_t *hardware) {
   if (!ensure_table(db)) return false;
   prepare();
   sqlite3_stmt *st=NULL;
   const char *sql="SELECT name,chip,offset,output,active_low,safe,device_class FROM server_gpio_blocks ORDER BY name";
   if (sqlite3_prepare_v2(db,sql,-1,&st,NULL)!=SQLITE_OK) return false;
   while (sqlite3_step(st)==SQLITE_ROW) {
      const char *name=(const char *)sqlite3_column_text(st,0);
      const char *chip=(const char *)sqlite3_column_text(st,1);
      int number=sqlite3_column_int(st,2);
      if (!gpio_name_valid(name) || !chip || strlen(chip)>=256 ||
          !valid_class((const char *)sqlite3_column_text(st,6)) ||
          number<0 || (block_list && block_list->len>=MAX_GPIO_BLOCKS)) {
         Log(LOG_WARN,"hardware.gpio","Invalid stored GPIO block; refusing to activate");
         continue;
      }
      if (find_block(name)) continue;
      gpio_block_t *b=new_block(name,chip,(const char *)sqlite3_column_text(st,6),(unsigned)number,
           sqlite3_column_int(st,3)!=0,sqlite3_column_int(st,4)!=0,sqlite3_column_int(st,5)!=0);
      g_ptr_array_add(block_list,b);
      if (!activate(hardware,b))
         Log(LOG_WARN,"hardware.gpio","GPIO %s unavailable on restore: %s",b->name,strerror(errno));
   }
   sqlite3_finalize(st);
   return true;
}
bool rr_gpio_blocks_add(sqlite3 *db,rr_hardware_t *hardware,const char *name,
                        const char *chip,const char *device_class,unsigned offset,bool output,bool active_low,bool safe) {
   if (!ensure_table(db) || !gpio_name_valid(name) || !chip ||
       !rrgpio_host_available() || !valid_class(device_class) || find_block(name) ||
       (block_list && block_list->len>=MAX_GPIO_BLOCKS)) {
      errno=EINVAL; return false;
   }
   char *canonical=realpath(chip,NULL);
   if (!canonical || strlen(canonical)>=256) {
      free(canonical);
      errno=EINVAL; return false;
   }
   rrgpio_line_info info;
   bool permitted=rrgpio_host_line(canonical,offset,&info) && !info.used;
   if (!permitted) {
      free(canonical);
      errno=EBUSY; return false;
   }
   prepare();
   gpio_block_t *b=new_block(name,canonical,device_class,offset,output,active_low,safe);
   free(canonical);
   if (!activate(hardware,b)) { g_free(b); return false; }
   sqlite3_stmt *st=NULL;
   const char *sql="INSERT INTO server_gpio_blocks(name,chip,offset,output,active_low,safe,device_class) VALUES(?,?,?,?,?,?,?)";
   bool ok=sqlite3_prepare_v2(db,sql,-1,&st,NULL)==SQLITE_OK;
   if (ok) {
      sqlite3_bind_text(st,1,b->name,-1,SQLITE_TRANSIENT);
      sqlite3_bind_text(st,2,b->chip,-1,SQLITE_TRANSIENT);
      sqlite3_bind_int(st,3,(int)b->offset);
      sqlite3_bind_int(st,4,b->output);
      sqlite3_bind_int(st,5,b->active_low);
      sqlite3_bind_int(st,6,b->safe);
      sqlite3_bind_text(st,7,b->device_class,-1,SQLITE_TRANSIENT);
      ok=sqlite3_step(st)==SQLITE_DONE;
   }
   sqlite3_finalize(st);
   if (!ok) {
      if (rr_hardware_release(b->device,GPIO_OWNER))
         (void)rr_hardware_remove(hardware,b->id);
      else Log(LOG_CRIT,"hardware.gpio","Release failed after DB error on %s; lease retained",b->name);
      g_free(b);
      errno=EIO;
      return false;
   }
   g_ptr_array_add(block_list,b);
   Log(LOG_AUDIT,"hardware.gpio","Created GPIO block %s %s:%u direction=%s safe=%u",
       b->name,b->chip,b->offset,b->output?"output":"input",b->safe);
   return true;
}
bool rr_gpio_blocks_remove(sqlite3 *db,rr_hardware_t *hardware,const char *name) {
   gpio_block_t *b=find_block(name);
   if (!db || !hardware || !b) { errno=ENOENT; return false; }
   drain_worker(); /* No worker can touch this lease after release. */
   if (!sql_exec(db,"BEGIN IMMEDIATE")) return false;
   sqlite3_stmt *st=NULL;
   bool ok=sqlite3_prepare_v2(db,"DELETE FROM server_gpio_blocks WHERE name=?",-1,&st,NULL)==SQLITE_OK;
   if (ok) {
      sqlite3_bind_text(st,1,name,-1,SQLITE_TRANSIENT);
      ok=sqlite3_step(st)==SQLITE_DONE;
   }
   sqlite3_finalize(st);
   if (ok && b->device) {
      ok=rr_hardware_release(b->device,GPIO_OWNER) &&
         rr_hardware_remove(hardware,b->id);
   }
   if (!ok) {
      (void)sql_exec(db,"ROLLBACK");
      return false;
   }
   if (!sql_exec(db,"COMMIT")) return false;
   g_ptr_array_remove(block_list,b);
   Log(LOG_AUDIT,"hardware.gpio","Removed GPIO block %s",name);
   return true;
}
void rr_gpio_blocks_foreach(rr_hardware_t *hardware,rr_gpio_block_visitor_t fn,void *user) {
   if (!fn) return;
   if (block_list) for (guint i=0;i<block_list->len;i++) {
      gpio_block_t *b=g_ptr_array_index(block_list,i);
      rr_gpio_block_info_t info={.id=b->name,.chip=b->chip,.offset=b->offset,
          .output=b->output,.active_low=b->active_low,.safe=b->safe,
          .online=online(b),.observed=g_atomic_int_get(&b->observed),
          .fault=g_atomic_int_get(&b->fault),.value=g_atomic_int_get(&b->value),
          .owner=GPIO_OWNER,.source="routing",.device_class=b->device_class};
      fn(&info,user);
   }
   /* Existing configured [gpio:*] hardware is surfaced as a control block
    * but remains owned by its rig/worker, not admin-writable. */
   for (size_t i=0;hardware && i<rr_hardware_count(hardware);i++) {
      const rr_hardware_device_t *d=rr_hardware_at(hardware,i);
      unsigned offset; bool output,active_low,safe;
      if (!rr_gpio_metadata(d,&offset,&output,&active_low,&safe)) continue;
      const char *id=rr_hardware_id(d);
      if (g_str_has_prefix(id,"gpio:") && find_block(id+5)) continue;
      rr_gpio_block_info_t info={.id=id,.chip=rr_hardware_path(d),
          .offset=offset,.output=output,.active_low=active_low,.safe=safe,
          .online=*rr_hardware_owner(d)!=0,.owner=rr_hardware_owner(d),
          .source="config",.device_class="gpio",.value=-1};
      fn(&info,user);
   }
}
size_t rr_gpio_blocks_count(void) { return block_list?block_list->len:0; }
const char *rr_gpio_blocks_name(size_t n) {
   return block_list && n<block_list->len
          ? ((gpio_block_t *)g_ptr_array_index(block_list,n))->name : NULL;
}
int rr_gpio_blocks_get(const char *name) {
   gpio_block_t *b=find_block(name);
   if (!online(b) || !g_atomic_int_get(&b->observed) ||
       g_atomic_int_get(&b->fault)) return -1;
   return g_atomic_int_get(&b->value);
}
bool rr_gpio_blocks_set(const char *name,bool value) {
   gpio_block_t *b=find_block(name);
   return b && b->output && queue(b,true,value);
}
void rr_gpio_blocks_shutdown(void) {
   if (poll_source) { g_source_remove(poll_source); poll_source=0; }
   drain_worker();
   g_clear_pointer(&block_list,g_ptr_array_unref);
}
