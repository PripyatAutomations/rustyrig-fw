// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/receiver.failover.h>
#include <string.h>
typedef struct {
   char *id;
   int priority;
   unsigned insertion;
} Candidate;
struct rr_failover_plan {
   GPtrArray *items;
   GHashTable *seen;
   guint cursor;
};
static void release(gpointer data) {
   Candidate *c = data;
   if (c) {
      g_free(c->id);
      g_free(c);
   }
}
rr_failover_plan_t *rr_failover_plan_new(void) {
   rr_failover_plan_t *p = g_new0(rr_failover_plan_t, 1);
   p->items = g_ptr_array_new_with_free_func(release);
   p->seen = g_hash_table_new(g_str_hash, g_str_equal);
   return p;
}
void rr_failover_plan_free(rr_failover_plan_t *p) {
   if (!p) {
      return;
   }
   g_hash_table_unref(p->seen);
   g_ptr_array_unref(p->items);
   g_free(p);
}
bool rr_failover_plan_add(rr_failover_plan_t *p, const char *id, int priority) {
   if (!p || !id || !*id || strlen(id) > 2048 || p->items->len >= 10000 || g_hash_table_contains(p->seen, id)) {
      return false;
   }
   Candidate *c = g_new0(Candidate, 1);
   c->id = g_strdup(id);
   c->priority = priority;
   c->insertion = p->items->len;
   g_ptr_array_add(p->items, c);
   g_hash_table_add(p->seen, c->id);
   return true;
}
unsigned rr_failover_plan_count(const rr_failover_plan_t *p) {
   return p ? p->items->len : 0;
}
static gint compare(gconstpointer pa, gconstpointer pb) {
   const Candidate *a = *(Candidate *const *)pa;
   const Candidate *b = *(Candidate *const *)pb;
   if (a->priority != b->priority) {
      return a->priority > b->priority ? -1 : 1;
   }
   return a->insertion < b->insertion ? -1 : a->insertion > b->insertion ? 1 : 0;
}
void rr_failover_plan_start(rr_failover_plan_t *p, bool random_order) {
   if (!p) {
      return;
   }
   p->cursor = 0;
   g_ptr_array_sort(p->items, compare);
   if (!random_order) {
      return;
   }
   /* Full Fisher-Yates uniform permutation without replacement. */
   for (guint i = p->items->len; i > 1; i--) {
      guint j = g_random_int_range(0, (gint)i);
      gpointer tmp = g_ptr_array_index(p->items, i - 1);
      g_ptr_array_index(p->items, i - 1) = g_ptr_array_index(p->items, j);
      g_ptr_array_index(p->items, j) = tmp;
   }
}
const char *rr_failover_plan_next(rr_failover_plan_t *p) {
   if (!p || p->cursor >= p->items->len) {
      return NULL;
   }
   const Candidate *c = g_ptr_array_index(p->items, p->cursor++);
   return c->id;
}
