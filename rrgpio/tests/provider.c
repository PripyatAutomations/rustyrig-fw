// SPDX-License-Identifier: GPL-2.0-only
#include <rrgpio/provider.h>
#include <assert.h>
#include <errno.h>
#include <stdio.h>
int main(void) {
   rrgpio_chip_info chip = {0};
   rrgpio_line_info line = {0};
   assert(rrgpio_provider_abi() == RRGPIO_PROVIDER_ABI);
   errno = 0;
   assert(!rrgpio_provider_line("/tmp/gpiochip0", 0, &line) && errno == EINVAL);
   errno = 0;
   assert(!rrgpio_provider_line("/dev/gpiochip0/../mem", 0, &line) && errno == EINVAL);
   errno = 0;
   assert(!rrgpio_provider_line("/dev/gpiochip", 0, &line) && errno == EINVAL);
   errno = 0;
   assert(!rrgpio_provider_claim("/dev/ttyUSB0", 0, true, false, false, "test") && errno == EINVAL);
   /* A machine without a GPIO controller is a valid test host. */
   for (unsigned i = 0; i < 128 && rrgpio_provider_chip(i, &chip); i++)
      assert(chip.lines > 0 && chip.path[0]);
   puts("PASS: gpio module ABI, path validation and read-only discovery");
   return 0;
}
