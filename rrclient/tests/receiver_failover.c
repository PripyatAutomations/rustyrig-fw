// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/receiver.failover.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void) {
   rr_failover_plan_t *p = rr_failover_plan_new();
   assert(p);
   assert(rr_failover_plan_add(p, "slow", 10));
   assert(rr_failover_plan_add(p, "fast", 100));
   assert(rr_failover_plan_add(p, "medium", 30));
   assert(!rr_failover_plan_add(p, "fast", 100));
   assert(rr_failover_plan_count(p) == 3);
   rr_failover_plan_start(p, false);
   assert(!strcmp(rr_failover_plan_next(p), "fast"));
   assert(!strcmp(rr_failover_plan_next(p), "medium"));
   assert(!strcmp(rr_failover_plan_next(p), "slow"));
   assert(!rr_failover_plan_next(p));
   rr_failover_plan_start(p, true);
   GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
   for (unsigned i = 0; i < 3; i++) {
      const char *next = rr_failover_plan_next(p);
      assert(next && !g_hash_table_contains(seen, next));
      g_hash_table_add(seen, (gpointer)next);
   }
   assert(!rr_failover_plan_next(p));
   assert(g_hash_table_size(seen) == 3);
   g_hash_table_unref(seen);
   rr_failover_plan_free(p);
   puts("PASS: sequential priority and randomized no-repeat connection candidates");
   return 0;
}
