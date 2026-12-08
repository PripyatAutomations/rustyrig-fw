// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <rustyrig/inventory.delta.h>
typedef struct { GPtrArray *rows; guint ops; } fixture_t;
static GPtrArray *rows(const char *const *values, guint n) {
   GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
   for (guint i = 0; i < n; i++) {
      g_ptr_array_add(a, g_strdup(values[i]));
   }
   return a;
}
static gboolean splice(guint index, const char *row, void *user) {
   fixture_t *f = user;
   f->ops++;
   if (row) {
      assert(index <= f->rows->len);
      g_ptr_array_insert(f->rows, index, g_strdup(row));
   } else {
      assert(index < f->rows->len);
      g_ptr_array_remove_index(f->rows, index);
   }
   return TRUE;
}
static guint check(const char *const *a, guint an, const char *const *b, guint bn) {
   GPtrArray *old = rows(a, an), *next = rows(b, bn);
   fixture_t f = {.rows = rows(a, an)};
   assert(rr_inventory_diff(old, next, splice, &f));
   assert(f.rows->len == next->len);
   for (guint i = 0; i < next->len; i++) {
      assert(!strcmp(g_ptr_array_index(f.rows, i), g_ptr_array_index(next, i)));
   }
   g_ptr_array_unref(old);
   g_ptr_array_unref(next);
   g_ptr_array_unref(f.rows);
   return f.ops;
}
int main(void) {
   const char *a[] = {"site", "rig", "vfo", "media", "media", "room"};
   const char *b[] = {"site", "rig", "new-vfo", "vfo", "media", "media", "room"};
   const char *c[] = {"site", "rig", "vfo:changed", "media", "media", "room"};
   const char *d[] = {"site", "room", "media", "rig", "media", "vfo"};
   assert(check(a, 6, a, 6) == 0);
   assert(check(NULL, 0, a, 6) == 6);
   assert(check(a, 6, NULL, 0) == 6);
   assert(check(a, 6, b, 7) == 1);
   assert(check(b, 7, a, 6) == 1);
   assert(check(a, 6, c, 6) == 2);
   check(a, 6, d, 6);
   /* A single changed row in a large catalog transfers two operations,
    * not its thousands of unchanged neighbors. */
   const char **large = g_new0(const char *, 4000);
   const char **updated = g_new0(const char *, 4000);
   for (guint i = 0; i < 4000; i++) {
      large[i] = g_strdup_printf("row-%u", i);
      updated[i] = large[i];
   }
   updated[2000] = "updated";
   assert(check(large, 4000, updated, 4000) == 2);
   for (guint i = 0; i < 4000; i++) {
      g_free((gpointer)large[i]);
   }
   g_free(large);
   g_free(updated);
   /* Exhaustively verify short sequences with duplicate identities. */
   const char *alphabet[] = {"a", "b", "c"};
   const char *left[5], *right[5];
   for (guint i = 0; i < 243; i++) {
      for (guint j = 0; j < 243; j++) {
         guint x = i, y = j;
         for (guint k = 0; k < 5; k++) {
            left[k] = alphabet[x % 3]; right[k] = alphabet[y % 3];
            x /= 3; y /= 3;
         }
         check(left, 5, right, 5);
      }
   }
   g_print("PASS: ordered inventory deltas, unchanged suppression, duplicates and large catalog updates\n");
}
