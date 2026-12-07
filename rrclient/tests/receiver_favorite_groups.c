// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/receiver.favorite-groups.h>
#include <glib/gstdio.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
int main(void) {
   char *tmp = g_dir_make_tmp("rr-sdr-favorites-XXXXXX", NULL);
   assert(tmp);
   char *path = g_build_filename(tmp, "groups.ini", NULL);
   g_setenv("RR_SDR_FAVORITES_PATH", path, TRUE);
   GPtrArray *groups = rr_receiver_favorite_groups();
   assert(groups->len == 0);
   g_ptr_array_unref(groups);
   assert(!rr_receiver_favorite_group_create(""));
   assert(rr_receiver_favorite_group_create("DX favorites"));
   assert(rr_receiver_favorite_group_create("Weather"));
   assert(!rr_receiver_favorite_group_create("Weather"));
   assert(rr_receiver_favorite_group_assign("https://station.example.invalid/", "DX favorites"));
   char *member = rr_receiver_favorite_group_of("https://station.example.invalid/");
   assert(member && !strcmp(member, "DX favorites"));
   g_free(member);
   assert(!rr_receiver_favorite_group_assign("https://station.example.invalid/", "Unknown"));
   groups = rr_receiver_favorite_groups();
   assert(groups->len == 2);
   g_ptr_array_unref(groups);
   assert(rr_receiver_favorite_group_rename("DX favorites", "DX"));
   assert(!rr_receiver_favorite_group_rename("DX", "Weather"));
   member = rr_receiver_favorite_group_of("https://station.example.invalid/");
   assert(member && !strcmp(member, "DX"));
   g_free(member);
   assert(rr_receiver_favorite_group_delete("DX"));
   member = rr_receiver_favorite_group_of("https://station.example.invalid/");
   assert(!member);
   assert(rr_receiver_favorite_group_assign("https://station.example.invalid/", "Weather"));
   assert(rr_receiver_favorite_group_assign("https://station.example.invalid/", NULL));
   assert(!rr_receiver_favorite_group_of("https://station.example.invalid/"));
   /* User SDR groups must not affect Favorites membership or vice versa. */
   assert(rr_receiver_user_group_create("Shortwave listeners"));
   assert(rr_receiver_user_group_create("FM broadcast"));
   assert(!rr_receiver_user_group_create("FM broadcast"));
   const char *receiver = "https://station.example.invalid/";
   assert(rr_receiver_user_group_assign(receiver, "Shortwave listeners"));
   member = rr_receiver_user_group_of(receiver);
   assert(member && !strcmp(member, "Shortwave listeners"));
   g_free(member);
   assert(rr_receiver_favorite_group_assign(receiver, "Weather"));
   member = rr_receiver_favorite_group_of(receiver);
   assert(member && !strcmp(member, "Weather"));
   g_free(member);
   assert(rr_receiver_user_group_delete("Shortwave listeners"));
   assert(!rr_receiver_user_group_of(receiver));
   member = rr_receiver_favorite_group_of(receiver);
   assert(member && !strcmp(member, "Weather"));
   g_free(member);
   assert(rr_receiver_user_group_assign(receiver, "FM broadcast"));
   assert(rr_receiver_user_group_assign(receiver, NULL));
   assert(!rr_receiver_user_group_of(receiver));
   assert(rr_receiver_user_group_delete("FM broadcast"));
   groups = rr_receiver_user_groups();
   assert(groups->len == 0);
   g_ptr_array_unref(groups);
   assert(g_unlink(path) == 0);
   assert(g_rmdir(tmp) == 0);
   g_free(path);
   g_free(tmp);
   puts("PASS: Favorites and independent User SDRs folders, membership persistence, safe deletion");
   return 0;
}
