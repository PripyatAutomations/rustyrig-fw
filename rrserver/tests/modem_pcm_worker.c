// SPDX-License-Identifier: GPL-2.0-only
/* Tiny test-only worker for named modem PCM ports. This is NOT a modem and
 * never requests PTT: fd4 is input PCM, fd5 is output PCM. */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <stdint.h>
#include <unistd.h>
static int send_all(int fd, const void *data, size_t bytes) {
   const uint8_t *cursor = data;
   while (bytes) {
      ssize_t n = write(fd, cursor, bytes);
      if (n < 0 && errno == EINTR) {
         continue;
      }
      if (n <= 0) {
         return 1;
      }
      cursor += (size_t)n;
      bytes -= (size_t)n;
   }
   return 0;
}
int main(void) {
   const uint8_t one[] = {1}, middle[] = {2, 3, 4, 5}, last[] = {6};
   if (send_all(5, one, sizeof(one))) {
      return 1;
   }
   usleep(15000);
   if (send_all(5, middle, sizeof(middle))) {
      return 1;
   }
   usleep(15000);
   if (send_all(5, last, sizeof(last))) {
      return 1;
   }
   uint8_t data[1024];
   for (;;) {
      ssize_t n = read(4, data, sizeof(data));
      if (n < 0 && errno == EINTR) {
         continue;
      }
      if (n <= 0) {
         break;
      }
      if (send_all(5, data, (size_t)n)) {
         return 1;
      }
      /* Two independent serial packets form one decoder record. */
      static const char first[] = "WEFAX_BEGIN 1 2";
      static const char rest[] = " 1 576 120\nWEFAX_LINE 1 0 2 0 2 10fe\nWEFAX_END 1\n";
      if (send_all(1, first, sizeof(first) - 1)) {
         return 1;
      }
      if (send_all(1, rest, sizeof(rest) - 1)) {
         return 1;
      }
   }
   return 0;
}
