// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_INVENTORY_DELTA_H
#define RR_INVENTORY_DELTA_H
#include <glib.h>
#include <string.h>
#define RR_INVENTORY_ROWS_MAX 8192u
#define RR_INVENTORY_BYTES_MAX (16u * 1024u * 1024u)
/* Rows are opaque canonical JSON strings. Preserve the server's ordering
 * and duplicate appearances. The callback receives sequential splice
 * indices, not indices into the original snapshot. NULL removes one row.
 * No payload is emitted for unchanged catalogs. */
typedef gboolean (*rr_inventory_splice_fn)(guint index, const char *row, void *user);
static inline gboolean rr_inventory_diff(const GPtrArray *old, const GPtrArray *next,
                                        rr_inventory_splice_fn emit, void *user) {
   if (!old || !next || !emit || old->len > RR_INVENTORY_ROWS_MAX || next->len > RR_INVENTORY_ROWS_MAX) {
      return FALSE;
   }
   GHashTable *counts = g_hash_table_new(g_str_hash, g_str_equal);
   GPtrArray *work = g_ptr_array_sized_new(old->len);
   for (guint i = 0; i < next->len; i++) {
      const char *row = g_ptr_array_index(next, i);
      guint count = GPOINTER_TO_UINT(g_hash_table_lookup(counts, row));
      g_hash_table_insert(counts, (gpointer)row, GUINT_TO_POINTER(count + 1));
   }
   for (guint i = 0; i < old->len; i++) {
      g_ptr_array_add(work, g_ptr_array_index(old, i));
   }
   gboolean ok = TRUE;
   for (guint i = work->len; ok && i > 0; i--) {
      const char *row = g_ptr_array_index(work, i - 1);
      guint count = GPOINTER_TO_UINT(g_hash_table_lookup(counts, row));
      if (count) {
         g_hash_table_replace(counts, (gpointer)row, GUINT_TO_POINTER(count - 1));
      } else {
         ok = emit(i - 1, NULL, user);
         g_ptr_array_remove_index(work, i - 1);
      }
   }
   for (guint i = 0; ok && i < next->len; i++) {
      const char *row = g_ptr_array_index(next, i);
      if (i < work->len && !strcmp(g_ptr_array_index(work, i), row)) {
         continue;
      }
      /* An existing row which moved needs only a remove and reinsert.
       * Appends and new rows do not shift any unchanged suffix on wire. */
      for (guint j = i + 1; j < work->len; j++) {
         if (!strcmp(g_ptr_array_index(work, j), row)) {
            ok = emit(j, NULL, user);
            g_ptr_array_remove_index(work, j);
            break;
         }
      }
      if (ok) {
         ok = emit(i, row, user);
         g_ptr_array_insert(work, i, (gpointer)row);
      }
   }
   g_hash_table_unref(counts);
   g_ptr_array_unref(work);
   return ok;
}
#endif
