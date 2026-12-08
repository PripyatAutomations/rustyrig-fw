// SPDX-License-Identifier: GPL-2.0-only
/* Optional process-local module. The host's future GPIO adapter binds the
 * provider ABI only after checking version and authorization. Loading alone
 * never claims a device, drives an output, or grants script privileges. */
#include <rrgpio/provider.h>
#include <librustyaxe/core.h>
__attribute__((weak)) rr_module_event_t modexports[] = {{0}};
bool rr_module_init(void) { return rrgpio_provider_abi() == RRGPIO_PROVIDER_ABI; }
void rr_module_shutdown(void) { }
