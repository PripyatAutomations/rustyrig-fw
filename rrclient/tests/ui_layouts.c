/* Validate every shipped model-only UI page with the real RustyUI loader.
 * No GTK display, remote server or radio hardware needed.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <librustyui/ui.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file(const char *path) {
   FILE *file = fopen(path, "rb");
   if (!file) return NULL;
   if (fseek(file, 0, SEEK_END)) {
      fclose(file);
      return NULL;
   }
   long n = ftell(file);
   if (n < 1 || n > 65536 || fseek(file, 0, SEEK_SET)) {
      fclose(file);
      return NULL;
   }
   char *buffer = malloc((size_t)n + 1);
   if (!buffer) {
      fclose(file);
      return NULL;
   }
   if (fread(buffer, 1, (size_t)n, file) != (size_t)n) {
      free(buffer);
      fclose(file);
      return NULL;
   }
   buffer[n] = 0;
   fclose(file);
   return buffer;
}
int main(void) {
   const char *dir = "rrscripts/ui";
   DIR *d = opendir(dir);
   if (!d) {
      perror(dir);
      return 1;
   }
   struct dirent *entry;
   int failures = 0, checked = 0;
   while ((entry = readdir(d))) {
      size_t n = strlen(entry->d_name);
      if (n < 5 || strcmp(entry->d_name + n - 4, ".rrs")) continue;
      char path[512];
      if (snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name) >=
          (int)sizeof(path)) {
         failures++;
         continue;
      }
      char *source = read_file(path);
      if (!source) {
         fprintf(stderr, "Unable to read %s\n", path);
         failures++;
         continue;
      }
      for (int backend = RRUI_TUI; backend <= RRUI_GTK3; backend++) {
         rrui_layout_t *layout = rrui_layout_new((rrui_backend_t)backend);
         if (!layout || !rrui_layout_load(layout, source) ||
             !rrui_layout_count(layout)) {
            fprintf(stderr, "FAIL %s (%s): %s\n", path,
                    backend == RRUI_TUI ? "TUI" : "GTK",
                    layout ? rrui_layout_error(layout) : "allocation error");
            failures++;
         } else {
            checked++;
         }
         rrui_layout_free(layout);
      }
      free(source);
   }
   closedir(d);
   if (failures) {
      fprintf(stderr, "%d UI layout load failures\n", failures);
      return 1;
   }
   printf("PASS: %d bundled RustyUI model layouts loaded\n", checked);
   return 0;
}
