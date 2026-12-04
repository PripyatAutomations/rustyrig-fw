/* SPDX-License-Identifier: GPL-2.0-only
 * Host-neutral script-owned audio ports and bounded PCM event protocol.
 * A port creates no audible route and never asserts PTT.
 */
#ifndef RR_SCRIPT_AUDIO_H
#define RR_SCRIPT_AUDIO_H
#include <librustyscript/runtime.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#define RR_SCRIPT_AUDIO_PORT_EVENT "script.audio.port"
#define RR_SCRIPT_AUDIO_PCM_EVENT "script.audio.pcm"
#define RR_SCRIPT_AUDIO_PORT_ID 64
#define RR_SCRIPT_AUDIO_MAX_FRAMES 960
typedef struct rrscript_audio rrscript_audio_t;
typedef struct {
   char id[RR_SCRIPT_AUDIO_PORT_ID]; /* rrs.<block>.<output> */
   unsigned rate;
   char action; /* 'A' attach / 'D' detach */
   char direction; /* 'O' output, 'I' recording input */
} rrscript_audio_port_message_t;
typedef struct {
   char id[RR_SCRIPT_AUDIO_PORT_ID];
   unsigned rate;
   unsigned frames;
   int16_t samples[RR_SCRIPT_AUDIO_MAX_FRAMES];
} rrscript_audio_pcm_message_t;
typedef void (*rrscript_audio_visit_fn)(const rrscript_audio_port_message_t *port,
                                        void *userdata);
rrscript_audio_t *rrscript_audio_new(void);
bool rrscript_audio_register(rrscript_audio_t *,rrs_vm_t *);
void rrscript_audio_free(rrscript_audio_t *);
void rrscript_audio_foreach(rrscript_audio_visit_fn,void *);
/* Script-only sequencing adapter; results are bounded operation IDs. */
unsigned rrscript_audio_play_vm(rrs_vm_t *vm,const char *rtttl,
                                const char *output,float gain);
bool rrscript_audio_stop_vm(rrs_vm_t *vm,unsigned id);
bool rrscript_audio_busy_vm(rrs_vm_t *vm,unsigned id);
bool rrscript_audio_port_matches_vm(rrs_vm_t *vm,const char *name,
                                     const char *qualified);
typedef struct {
   char port[RR_SCRIPT_AUDIO_PORT_ID];
   unsigned id;
   bool stopped;
} rrscript_audio_finished_message_t;
#endif
