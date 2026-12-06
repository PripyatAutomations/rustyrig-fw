// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_SERVER_MODEM_RATE_H
#define RR_SERVER_MODEM_RATE_H
#include <string.h>
#include <stdbool.h>

/* The last worker argument declares genuine capture PCM clock, not an
 * upsampled 16k stream. Keep this pure so parser validation can run without
 * a live server, radio, or DSP worker. */
static inline unsigned rr_modem_hq_rate_from_command(const char *command) {
   if (!command) {
      return 0;
   }
   const char *cmd = strstr(command, "rrmodem-aprs 9600 ");
   if (cmd) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-aprs 9600 ");
   } else if ((cmd = strstr(command, "rrmodem-multimon "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-multimon ");
      const char *rate = strrchr(cmd, ' ');
      if (!rate || rate == cmd) {
         return 0;
      }
      /* Exactly one mode token before the native PCM rate. */
      for (const char *p = cmd; p < rate; p++) {
         if (*p == ' ' || *p == '\t') {
            return 0;
         }
      }
      cmd = rate + 1;
   } else if ((cmd = strstr(command, "rrmodem-navtex "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-navtex ");
      const char *mode_end = strchr(cmd, ' ');
      if (!mode_end || mode_end == cmd) {
         return 0;
      }
      size_t n = (size_t)(mode_end - cmd);
      if (!((n == 7 && !strncmp(cmd, "SITOR-B", 7)) || (n == 8 && !strncmp(cmd, "SITOR-BR", 8)) || (n == 7 && !strncmp(cmd, "AMTOR-B", 7)) ||
            (n == 8 && !strncmp(cmd, "AMTOR-BR", 8)))) {
         return 0;
      }
      const char *rate = strchr(mode_end + 1, ' ');
      if (!rate || rate == mode_end + 1) {
         return 0;
      }
      for (const char *p = mode_end + 1; p < rate; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
      }
      cmd = rate + 1;
   } else if ((cmd = strstr(command, "rrmodem-pi4 "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-pi4 ");
      const char *call_end = strchr(cmd, ' ');
      if (!call_end || call_end == cmd || call_end - cmd > 8) {
         return 0;
      }
      for (const char *p = cmd; p < call_end; p++) {
         if (!((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '/')) {
            return 0;
         }
      }
      const char *center_end = strchr(call_end + 1, ' ');
      if (!center_end || center_end == call_end + 1) {
         return 0;
      }
      unsigned center = 0;
      for (const char *p = call_end + 1; p < center_end; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
         center = center * 10u + (unsigned)(*p - '0');
         if (center > 2500) {
            return 0;
         }
      }
      if (center < 400) {
         return 0;
      }
      cmd = center_end + 1;
   } else if ((cmd = strstr(command, "rrmodem-rsid "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-rsid ");
      const char *end = strchr(cmd, ' ');
      if (!end || end == cmd) {
         return 0;
      }
      unsigned center = 0;
      for (const char *p = cmd; p < end; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
         center = center * 10u + (unsigned)(*p - '0');
         if (center > 3700u) {
            return 0;
         }
      }
      if (center < 300) {
         return 0;
      }
      cmd = end + 1;
   } else if ((cmd = strstr(command, "rrmodem-ifkp ")) || (cmd = strstr(command, "rrmodem-fsq "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      const bool fsq = !strncmp(cmd, "rrmodem-fsq ", 12);
      cmd += fsq ? 12 : 13;
      const char *end = strchr(cmd, ' ');
      if (!end || end == cmd) {
         return 0;
      }
      size_t len = (size_t)(end - cmd);
      static const char *const ifkp[] = {"IFKP05", "IFKP1", "IFKP2"};
      static const char *const fsq_modes[] = {"FSQ15", "FSQ2", "FSQ3", "FSQ45", "FSQ6"};
      bool valid = false;
      if (fsq) {
         for (size_t i = 0; i < sizeof(fsq_modes) / sizeof(fsq_modes[0]); i++) {
            if (strlen(fsq_modes[i]) == len && !strncmp(cmd, fsq_modes[i], len)) {
               valid = true;
            }
         }
      } else {
         for (size_t i = 0; i < sizeof(ifkp) / sizeof(ifkp[0]); i++) {
            if (strlen(ifkp[i]) == len && !strncmp(cmd, ifkp[i], len)) {
               valid = true;
            }
         }
      }
      if (!valid) {
         return 0;
      }
      const char *rate = strchr(end + 1, ' ');
      if (!rate || rate == end + 1) {
         return 0;
      }
      for (const char *p = end + 1; p < rate; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
      }
      cmd = rate + 1;
   } else if ((cmd = strstr(command, "rrmodem-contestia "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-contestia ");
      const char *first = strchr(cmd, ' ');
      if (!first || first == cmd) {
         return 0;
      }
      unsigned tones = 0;
      for (const char *p = cmd; p < first; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
         tones = tones * 10u + (unsigned)(*p - '0');
         if (tones > 64) {
            return 0;
         }
      }
      if (tones != 4 && tones != 8 && tones != 16 && tones != 32 && tones != 64) {
         return 0;
      }
      const char *second = strchr(first + 1, ' ');
      if (!second || second == first + 1) {
         return 0;
      }
      unsigned bandwidth = 0;
      for (const char *p = first + 1; p < second; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
         bandwidth = bandwidth * 10u + (unsigned)(*p - '0');
         if (bandwidth > 2000) {
            return 0;
         }
      }
      if (bandwidth != 125 && bandwidth != 250 && bandwidth != 500 && bandwidth != 1000 && bandwidth != 2000) {
         return 0;
      }
      cmd = second + 1;
   } else if ((cmd = strstr(command, "rrmodem-domino "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-domino ");
      const char *end = strchr(cmd, ' ');
      if (!end || end == cmd) {
         return 0;
      }
      size_t n = (size_t)(end - cmd);
      if (n < 9 || n > 11 || strncmp(cmd, "DOMINOEX", 8)) {
         return 0;
      }
      size_t digits = n - 8;
      if (cmd[n - 1] == 'R') {
         digits--;
      }
      if (!((digits == 1 && cmd[8] == '5') || (digits == 2 && cmd[8] == '1' && (cmd[9] == '1' || cmd[9] == '6')) ||
            (digits == 2 && cmd[8] == '2' && cmd[9] == '2'))) {
         return 0;
      }
      const char *rate = strchr(end + 1, ' ');
      if (!rate || rate == end + 1) {
         return 0;
      }
      for (const char *p = end + 1; p < rate; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
      }
      cmd = rate + 1;
   } else if ((cmd = strstr(command, "rrmodem-throb "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-throb ");
      const char *end = strchr(cmd, ' ');
      if (!end || end == cmd) {
         return 0;
      }
      size_t size = (size_t)(end - cmd);
      size_t prefix = 0;
      if (size >= 6 && !strncmp(cmd, "THROBX", 6)) {
         prefix = 6;
      } else if (size >= 5 && !strncmp(cmd, "THROB", 5)) {
         prefix = 5;
      } else {
         return 0;
      }
      if ((size != prefix + 1 && size != prefix + 2) || (cmd[prefix] != '1' && cmd[prefix] != '2' && cmd[prefix] != '4') ||
          (size == prefix + 2 && cmd[prefix + 1] != 'R')) {
         return 0;
      }
      const char *rate = strchr(end + 1, ' ');
      if (!rate || rate == end + 1) {
         return 0;
      }
      for (const char *p = end + 1; p < rate; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
      }
      cmd = rate + 1;
   } else if ((cmd = strstr(command, "rrmodem-cw "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-cw ");
      const char *speed_end = strchr(cmd, ' ');
      if (!speed_end || speed_end == cmd) {
         return 0;
      }
      unsigned speed = 0;
      for (const char *p = cmd; p < speed_end; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
         speed = speed * 10u + (unsigned)(*p - '0');
         if (speed > 60u) {
            return 0;
         }
      }
      if (speed < 5u) {
         return 0;
      }
      const char *rate = strchr(speed_end + 1, ' ');
      if (!rate || rate == speed_end + 1) {
         return 0;
      }
      unsigned tone = 0;
      for (const char *p = speed_end + 1; p < rate; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
         tone = tone * 10u + (unsigned)(*p - '0');
         if (tone > 5000u) {
            return 0;
         }
      }
      if (tone < 300u) {
         return 0;
      }
      cmd = rate + 1;
      /* The optional FSK Morse shift follows the true PCM rate. */
      const char *shift = strchr(cmd, ' ');
      if (shift) {
         unsigned spacing = 0;
         if (!strcmp(shift + 1, "250")) {
            spacing = 250;
         } else if (!strcmp(shift + 1, "400")) {
            spacing = 400;
         } else {
            return 0;
         }
         if (tone < spacing + 200u) {
            return 0;
         }
         size_t rate_len = (size_t)(shift - cmd);
         if (rate_len == 5 && !strncmp(cmd, "44100", 5)) {
            return 44100;
         }
         if (rate_len == 5 && !strncmp(cmd, "48000", 5)) {
            return 48000;
         }
         return 0;
      }
   } else if ((cmd = strstr(command, "rrmodem-thor "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-thor ");
      const char *end = strchr(cmd, ' ');
      if (!end || end == cmd) {
         return 0;
      }
      size_t n = (size_t)(end - cmd);
      if (n < 5 || n > 7 || strncmp(cmd, "THOR", 4)) {
         return 0;
      }
      size_t digits = n - 4;
      if (cmd[n - 1] == 'R') {
         digits--;
      }
      if (!((digits == 1 && (cmd[4] == '4' || cmd[4] == '5' || cmd[4] == '8')) ||
            (digits == 2 && ((cmd[4] == '1' && (cmd[5] == '1' || cmd[5] == '6')) || (cmd[4] == '2' && cmd[5] == '2'))))) {
         return 0;
      }
      if (n != digits + 4 && cmd[n - 1] != 'R') {
         return 0;
      }
      const char *rate = strchr(end + 1, ' ');
      if (!rate || rate == end + 1) {
         return 0;
      }
      for (const char *p = end + 1; p < rate; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
      }
      cmd = rate + 1;
   } else if ((cmd = strstr(command, "rrmodem-mfsk "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-mfsk ");
      /* MFSK16/32/64 MODE CENTER_HZ RATE, no extra arguments. */
      const char *end = strchr(cmd, ' ');
      if (!end || end == cmd) {
         return 0;
      }
      size_t n = (size_t)(end - cmd);
      if (n != 6 && n != 7) {
         return 0;
      }
      if (strncmp(cmd, "MFSK", 4) || !((cmd[4] == '1' && cmd[5] == '6') || (cmd[4] == '3' && cmd[5] == '2') || (cmd[4] == '6' && cmd[5] == '4')) ||
          (n == 7 && cmd[6] != 'R')) {
         return 0;
      }
      const char *rate = strchr(end + 1, ' ');
      if (!rate || rate == end + 1) {
         return 0;
      }
      for (const char *p = end + 1; p < rate; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
      }
      cmd = rate + 1;
   } else if ((cmd = strstr(command, "rrmodem-hell "))) {
      if (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ') {
         return 0;
      }
      cmd += strlen("rrmodem-hell ");
      /* FeldHell CENTER_HZ RATE. Exactly one decimal center argument. */
      const char *end = strchr(cmd, ' ');
      if (!end || end == cmd || !end[1] || strchr(end + 1, ' ')) {
         return 0;
      }
      for (const char *p = cmd; p < end; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
      }
      cmd = end + 1;
   } else {
      cmd = strstr(command, "rrmodem-rtty ");
      if (!cmd || (cmd != command && cmd[-1] != '/' && cmd[-1] != ' ')) {
         return 0;
      }
      cmd += strlen("rrmodem-rtty ");
      /* RTTY MODE MARK_HZ RATE; no shell expressions or extra tokens. */
      const char *mode_end = strchr(cmd, ' ');
      const char *rate = strrchr(cmd, ' ');
      if (!mode_end || mode_end == cmd || !rate || mode_end >= rate || mode_end + 1 == rate) {
         return 0;
      }
      for (const char *p = mode_end + 1; p < rate; p++) {
         if (*p < '0' || *p > '9') {
            return 0;
         }
      }
      cmd = rate + 1;
   }
   if (!strcmp(cmd, "44100")) {
      return 44100;
   }
   if (!strcmp(cmd, "48000")) {
      return 48000;
   }
   return 0;
}
#endif
