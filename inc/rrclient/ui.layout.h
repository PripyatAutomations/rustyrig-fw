/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RRCLIENT_UI_LAYOUT_H
#define RRCLIENT_UI_LAYOUT_H
#include <librustyui/form.h>
#include <glib.h>
typedef struct {
   const char *id;
   rrui_kind_t kind;
   bool masked;
} rrclient_ui_required_t;
/* Load first usable layout, user > administrator > distribution. */
rrui_form_t *rrclient_ui_layout_load(const char *file, rrui_kind_t root, const rrclient_ui_required_t *required, size_t count, rrui_action_fn action);
/* Ordered cfgwizard/<index>-<scope>-<name>.rrs paths, for server or client.
 * Caller owns the array and strings. Individual files use normal fallback. */
GPtrArray *rrclient_ui_wizard_pages(const char *scope);
rrui_form_t *rrclient_ui_layout_load_backend(const char *file, rrui_backend_t backend, rrui_kind_t root,
   const rrclient_ui_required_t *required, size_t count, rrui_action_fn action);
#endif
