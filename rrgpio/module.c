// SPDX-License-Identifier: GPL-2.0-only
/* Optional libgpiod-v2 module. No GPIO is claimed just by loading.
 * Registration uses a stable table; the host owns configured block leases. */
#include <rrgpio/host.h>
#include <librustyaxe/core.h>
__attribute__((weak)) rr_module_event_t modexports[] = {{0}};
static const rrgpio_host_driver gpio_driver = {
   .abi = RRGPIO_PROVIDER_ABI,
   .chip = rrgpio_provider_chip,
   .line = rrgpio_provider_line,
   .claim = rrgpio_provider_claim,
   .read = rrgpio_line_read,
   .write = rrgpio_line_write,
   .release = rrgpio_line_release,
   .destroy = rrgpio_line_destroy,
};
bool rr_module_init(void) { return rrgpio_host_register(&gpio_driver); }
void rr_module_shutdown(void) { rrgpio_host_unregister(&gpio_driver); }
