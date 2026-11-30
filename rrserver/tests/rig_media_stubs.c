// SPDX-License-Identifier: GPL-2.0-only
/* Registry-only tests do not start a media host. Keep its lifetime hooks
 * inert here instead of linking a full fwdsp/GLib audio subsystem. */
struct rr_server_rig;
void rrserver_media_audio_attach_rig(struct rr_server_rig *radio) {
   (void)radio;
}
void rrserver_media_audio_detach_rig(struct rr_server_rig *radio) {
   (void)radio;
}
