// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_RECEIVER_FAILOVER_H
#define RRCLIENT_RECEIVER_FAILOVER_H
#include <glib.h>
#include <stdbool.h>
typedef struct rr_failover_plan rr_failover_plan_t;
rr_failover_plan_t *rr_failover_plan_new(void);
void rr_failover_plan_free(rr_failover_plan_t *p);
bool rr_failover_plan_add(rr_failover_plan_t *p, const char *id, int priority);
unsigned rr_failover_plan_count(const rr_failover_plan_t *p);
/* Sequential = descending priority, stable ties; random = unique shuffle. */
void rr_failover_plan_start(rr_failover_plan_t *p, bool random_order);
const char *rr_failover_plan_next(rr_failover_plan_t *p);
#endif
