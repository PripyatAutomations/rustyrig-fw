// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRGPIO_LINE_H
#define RRGPIO_LINE_H
#include <stdbool.h>
#include <stdint.h>
/* GTK-free libgpiod v2 line lease. This API is shared by rrclient/rrserver;
 * only the host executing the graph opens its own /dev/gpiochip lines. */
typedef struct rrgpio_line rrgpio_line;
rrgpio_line *rrgpio_line_claim(const char *chip,unsigned offset,bool output,
                               bool active_low,bool safe,const char *consumer);
/* Restore the logical safe state before releasing an output. The handle is
 * retained on failure so the owner can retry or log a hardware fault. */
bool rrgpio_line_release(rrgpio_line *line);
void rrgpio_line_destroy(rrgpio_line *line);
int rrgpio_line_read(const rrgpio_line *line);
bool rrgpio_line_write(rrgpio_line *line,bool active);
#endif
