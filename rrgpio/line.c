// SPDX-License-Identifier: GPL-2.0-only
#include <rrgpio/line.h>
#include <errno.h>
#include <stdlib.h>
#ifdef USE_GPIO
#include <gpiod.h>
struct rrgpio_line {
   struct gpiod_line_request *request;
   unsigned offset;
   bool output, safe;
};
rrgpio_line *rrgpio_line_claim(const char *path, unsigned offset, bool output, bool active_low, bool safe, const char *consumer) {
   if (!path || !*path || !consumer || !*consumer) {
      errno = EINVAL;
      return NULL;
   }
   struct gpiod_chip *chip = gpiod_chip_open(path);
   if (!chip) {
      return NULL;
   }
   struct gpiod_line_settings *settings = gpiod_line_settings_new();
   struct gpiod_line_config *config = gpiod_line_config_new();
   struct gpiod_request_config *request = gpiod_request_config_new();
   rrgpio_line *line = calloc(1, sizeof(*line));
   bool ok = settings && config && request && line;
   if (ok) {
      gpiod_request_config_set_consumer(request, consumer);
      gpiod_line_settings_set_active_low(settings, active_low);
      ok = gpiod_line_settings_set_direction(settings, output ? GPIOD_LINE_DIRECTION_OUTPUT : GPIOD_LINE_DIRECTION_INPUT) == 0 &&
           gpiod_line_settings_set_output_value(settings, safe ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE) == 0 &&
           gpiod_line_config_add_line_settings(config, &offset, 1, settings) == 0;
      if (ok) {
         line->request = gpiod_chip_request_lines(chip, request, config);
      }
      ok = ok && line->request;
   }
   int saved = errno;
   if (request) {
      gpiod_request_config_free(request);
   }
   if (config) {
      gpiod_line_config_free(config);
   }
   if (settings) {
      gpiod_line_settings_free(settings);
   }
   gpiod_chip_close(chip);
   if (!ok) {
      free(line);
      errno = saved ? saved : EIO;
      return NULL;
   }
   line->offset = offset;
   line->output = output;
   line->safe = safe;
   return line;
}
bool rrgpio_line_release(rrgpio_line *line) {
   if (!line) {
      errno = EINVAL;
      return false;
   }
   if (!line->request) {
      return true;
   }
   if (line->output && gpiod_line_request_set_value(line->request, line->offset, line->safe ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE) < 0) {
      return false;
   }
   gpiod_line_request_release(line->request);
   line->request = NULL;
   return true;
}
void rrgpio_line_destroy(rrgpio_line *line) {
   if (!line) {
      return;
   }
   if (line->request) {
      /* Forced release on fault: caller must report failed safe restore. */
      if (!rrgpio_line_release(line) && line->request) {
         gpiod_line_request_release(line->request);
      }
   }
   free(line);
}
int rrgpio_line_read(const rrgpio_line *line) {
   if (!line || !line->request) {
      errno = EPERM;
      return -1;
   }
   return gpiod_line_request_get_value(line->request, line->offset);
}
bool rrgpio_line_write(rrgpio_line *line, bool active) {
   if (!line || !line->request || !line->output) {
      errno = EPERM;
      return false;
   }
   return gpiod_line_request_set_value(line->request, line->offset, active ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE) == 0;
}
#else
struct rrgpio_line {
   int unused;
};
rrgpio_line *rrgpio_line_claim(const char *path, unsigned offset, bool output, bool active_low, bool safe, const char *consumer) {
   (void)path;
   (void)offset;
   (void)output;
   (void)active_low;
   (void)safe;
   (void)consumer;
   errno = ENOTSUP;
   return NULL;
}
bool rrgpio_line_release(rrgpio_line *line) {
   (void)line;
   errno = ENOTSUP;
   return false;
}
void rrgpio_line_destroy(rrgpio_line *line) {
   free(line);
}
int rrgpio_line_read(const rrgpio_line *line) {
   (void)line;
   errno = ENOTSUP;
   return -1;
}
bool rrgpio_line_write(rrgpio_line *line, bool active) {
   (void)line;
   (void)active;
   errno = ENOTSUP;
   return false;
}
#endif
