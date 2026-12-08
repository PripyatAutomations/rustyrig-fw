// SPDX-License-Identifier: GPL-2.0-only
/* rrserver GPIO hardware registry adapter. libgpiod is private to the
 * optional rustyrig-server-gpiod module; rrserver never links its SDK.
 * Existing configured [gpio:*] mappings retain lazy, exclusive claims. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>
#include <librustyaxe/core.h>
#include <rrserver/gpio.private.h>
#include <rrgpio/host.h>

typedef struct {
   char *path;
   unsigned offset;
   bool output, active_low, safe;
   rrgpio_line *request;
} gpio_line_t;

static bool line_release(void *data) {
   gpio_line_t *line = data;
   if (!line->request) return true;
   if (!rrgpio_host_release_line(line->request)) return false;
   rrgpio_host_destroy_line(line->request);
   line->request = NULL;
   return true;
}
static void line_destroy(void *data) {
   gpio_line_t *line = data;
   if (!line_release(line)) {
      Log(LOG_CRIT, "hardware.gpio", "Cannot restore safe value on %s:%u: %s",
          line->path, line->offset, strerror(errno));
      rrgpio_host_destroy_line(line->request);
   }
   g_free(line->path);
   g_free(line);
}
static bool line_claim(void *data, const char *owner) {
   gpio_line_t *line = data;
   line->request = rrgpio_host_claim_line(line->path, line->offset,
                       line->output, line->active_low, line->safe, owner);
   return line->request != NULL;
}
static const rr_hardware_driver_t gpio_api = {line_claim, line_release, line_destroy};

bool rr_gpio_discover(rr_hardware_t *registry) {
   if (!rrgpio_host_available()) {
      Log(LOG_INFO, "hardware.gpio", "Optional rustyrig-server-gpiod provider unavailable");
      return true;
   }
   bool ok = true;
   /* Bound the scan; failed inspection of one chip must not hide the
    * remaining physical chips, but the module can return ENOENT at the end. */
   for (unsigned i=0; i<256; ++i) {
      rrgpio_chip_info chip;
      if (!rrgpio_host_chip(i, &chip)) {
         if (errno != ENOENT)
            Log(LOG_WARN, "hardware.gpio", "Cannot inspect GPIO chip index %u: %s", i, strerror(errno));
         break;
      }
      rr_hardware_spec_t spec = {.id=chip.path, .path=chip.path,
                                 .kind="gpio-chip", .driver="gpiod"};
      if (!rr_hardware_find(registry, chip.path) && !rr_hardware_add(registry, &spec))
         ok = false;
      Log(LOG_INFO, "hardware.gpio", "%s: %s (%u lines)", chip.path, chip.label, chip.lines);
   }
   return ok;
}

bool rr_gpio_add_line(rr_hardware_t *registry, const char *id, const char *path,
                      unsigned offset, bool output, bool active_low, bool safe) {
   if (!rrgpio_host_available()) { errno=ENOTSUP; return false; }
   for (size_t i=0; i<rr_hardware_count(registry); i++) {
      const rr_hardware_device_t *d=rr_hardware_at(registry,i);
      if (strcmp(rr_hardware_driver(d),"gpiod-line")) continue;
      const gpio_line_t *other=rr_hardware_data(d);
      if (!strcmp(other->path,path) && other->offset==offset) {
         errno=EBUSY; return false;
      }
   }
   rrgpio_line_info info;
   if (!rrgpio_host_line(path, offset, &info)) return false;
   if (info.used) { errno=EBUSY; return false; }
   if (!rr_hardware_find(registry,path)) {
      rr_hardware_spec_t parent={.id=path,.path=path,.kind="gpio-chip",.driver="gpiod"};
      if (!rr_hardware_add(registry,&parent)) return false;
   }
   gpio_line_t *line=g_new0(gpio_line_t,1);
   *line=(gpio_line_t){.path=g_strdup(path),.offset=offset,
                      .output=output,.active_low=active_low,.safe=safe};
   rr_hardware_spec_t spec={.id=id,.path=path,.parent=path,
       .kind=output?"gpio-output":"gpio-input",
       .driver="gpiod-line",.api=&gpio_api,.data=line};
   if (rr_hardware_add(registry,&spec)) return true;
   line_destroy(line);
   errno=EINVAL;
   return false;
}
static gpio_line_t *claimed_line(const rr_hardware_device_t *device) {
   if (!device || strcmp(rr_hardware_driver(device),"gpiod-line") ||
       !*rr_hardware_owner(device)) { errno=EPERM; return NULL; }
   return rr_hardware_data(device);
}
int rr_gpio_read(const rr_hardware_device_t *device) {
   gpio_line_t *line=claimed_line(device);
   return line?rrgpio_host_read_line(line->request):-1;
}
bool rr_gpio_write(const rr_hardware_device_t *device,bool active) {
   gpio_line_t *line=claimed_line(device);
   if (!line || !line->output) { errno=EPERM; return false; }
   return rrgpio_host_write_line(line->request,active);
}

bool rr_gpio_metadata(const rr_hardware_device_t *device, unsigned *offset,
                      bool *output, bool *active_low, bool *safe) {
   if (!device || strcmp(rr_hardware_driver(device),"gpiod-line")) return false;
   const gpio_line_t *line=rr_hardware_data(device);
   if (!line) return false;
   if (offset) *offset=line->offset;
   if (output) *output=line->output;
   if (active_low) *active_low=line->active_low;
   if (safe) *safe=line->safe;
   return true;
}
