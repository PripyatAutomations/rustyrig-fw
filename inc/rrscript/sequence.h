/* SPDX-License-Identifier: GPL-2.0-only
 * Per-script core-only sequence graph, shared by client and server hosts.
 */
#ifndef RR_SCRIPT_SEQUENCE_H
#define RR_SCRIPT_SEQUENCE_H
#include <librustyscript/runtime.h>
typedef struct rrscript_sequence rrscript_sequence_t;
rrscript_sequence_t *rrscript_sequence_new(void);
bool rrscript_sequence_register(rrscript_sequence_t *, rrs_vm_t *);
void rrscript_sequence_free(rrscript_sequence_t *);
#endif
