/* SPDX-License-Identifier: GPL-2.0-only */
/* Compatibility translation unit. The complete reusable GTK renderer,
 * including typed ports, cables, hit testing and layout, now lives under
 * librustyaxe/librustyui instead of RustyRig.
 *
 * Compile this in exactly one source file; embedders may use the same shared
 * implementation header without including any rrclient or rrserver headers.
 */
#include <librustyui/gtk.patchbay.render-impl.h>
