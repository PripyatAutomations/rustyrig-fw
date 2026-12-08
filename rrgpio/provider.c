// SPDX-License-Identifier: GPL-2.0-only
#include <rrgpio/provider.h>
#include <gpiod.h>
#include <glob.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

static bool chip_path(const char *path) {
   static const char prefix[] = "/dev/gpiochip";
   if (!path || strncmp(path, prefix, sizeof(prefix)-1)) return false;
   path += sizeof(prefix)-1;
   if (!isdigit((unsigned char)*path)) return false;
   for (; *path; ++path) if (!isdigit((unsigned char)*path)) return false;
   return true;
}
static void copy(char *dst, size_t cap, const char *src) {
   snprintf(dst, cap, "%s", src ? src : "");
}
unsigned rrgpio_provider_abi(void) { return RRGPIO_PROVIDER_ABI; }

bool rrgpio_provider_chip(unsigned index, rrgpio_chip_info *out) {
   if (!out) { errno = EINVAL; return false; }
   memset(out, 0, sizeof(*out));
   glob_t paths = {0};
   int ret = glob("/dev/gpiochip*", 0, NULL, &paths);
   if (ret || index >= paths.gl_pathc) {
      globfree(&paths);
      errno = ret == GLOB_NOMATCH || !ret ? ENOENT : EIO;
      return false;
   }
   const char *path = paths.gl_pathv[index];
   struct gpiod_chip *chip = gpiod_chip_open(path);
   if (!chip) { globfree(&paths); return false; }
   struct gpiod_chip_info *info = gpiod_chip_get_info(chip);
   if (info) {
      copy(out->path, sizeof(out->path), path);
      copy(out->name, sizeof(out->name), gpiod_chip_info_get_name(info));
      copy(out->label, sizeof(out->label), gpiod_chip_info_get_label(info));
      out->lines = (unsigned)gpiod_chip_info_get_num_lines(info);
      gpiod_chip_info_free(info);
   }
   gpiod_chip_close(chip);
   globfree(&paths);
   return info != NULL;
}

bool rrgpio_provider_line(const char *path, unsigned offset, rrgpio_line_info *out) {
   if (!out || !chip_path(path)) {
      errno = EINVAL;
      return false;
   }
   memset(out, 0, sizeof(*out));
   struct gpiod_chip *chip = gpiod_chip_open(path);
   if (!chip) return false;
   struct gpiod_line_info *info = gpiod_chip_get_line_info(chip, offset);
   if (info) {
      out->offset = offset;
      out->used = gpiod_line_info_is_used(info);
      out->active_low = gpiod_line_info_is_active_low(info);
      copy(out->name, sizeof(out->name), gpiod_line_info_get_name(info));
      copy(out->consumer, sizeof(out->consumer), gpiod_line_info_get_consumer(info));
      gpiod_line_info_free(info);
   }
   gpiod_chip_close(chip);
   return info != NULL;
}
rrgpio_line *rrgpio_provider_claim(const char *chip, unsigned offset, bool output,
                                    bool active_low, bool safe, const char *consumer) {
   if (!chip_path(chip)) {
      errno = EINVAL;
      return NULL;
   }
   /* Re-validate at claim time: UI inventory is never authority. */
   rrgpio_line_info info;
   if (!rrgpio_provider_line(chip, offset, &info)) return NULL;
   if (info.used) { errno = EBUSY; return NULL; }
   return rrgpio_line_claim(chip, offset, output, active_low, safe, consumer);
}
