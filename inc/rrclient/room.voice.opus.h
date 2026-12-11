// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_ROOM_VOICE_OPUS_H
#define RR_ROOM_VOICE_OPUS_H
/* Resolve the already packaged libopus runtime without requiring headers or
 * linking the GTK client against an optional encoder dependency. */
#include <glib.h>
#include <stdint.h>
#include <dlfcn.h>
#include <string.h>
typedef struct {
   void *handle;
   void *(*encoder_create)(int, int, int, int *);
   void (*encoder_destroy)(void *);
   int (*encode)(void *, const int16_t *, int, unsigned char *, int);
   void *(*decoder_create)(int, int, int *);
   void (*decoder_destroy)(void *);
   int (*decode)(void *, const unsigned char *, int, int16_t *, int, int);
} rr_voice_opus_api_t;
static gpointer rr_voice_opus_open(gpointer unused) {
   (void)unused;
   static rr_voice_opus_api_t api;
   api.handle = dlopen("libopus.so.0", RTLD_NOW | RTLD_LOCAL);
   if (!api.handle) return NULL;
#define RR_OPUS_SYM(member, name) do { \
   void *symbol = dlsym(api.handle, name); \
   if (!symbol) goto unavailable; \
   memcpy(&api.member, &symbol, sizeof(api.member)); \
} while (0)
   RR_OPUS_SYM(encoder_create, "opus_encoder_create");
   RR_OPUS_SYM(encoder_destroy, "opus_encoder_destroy");
   RR_OPUS_SYM(encode, "opus_encode");
   RR_OPUS_SYM(decoder_create, "opus_decoder_create");
   RR_OPUS_SYM(decoder_destroy, "opus_decoder_destroy");
   RR_OPUS_SYM(decode, "opus_decode");
#undef RR_OPUS_SYM
   return &api;
unavailable:
   dlclose(api.handle);
   memset(&api, 0, sizeof(api));
   return NULL;
}
static inline rr_voice_opus_api_t *rr_voice_opus_api(void) {
   static GOnce once = G_ONCE_INIT;
   return g_once(&once, rr_voice_opus_open, NULL);
}
#endif
