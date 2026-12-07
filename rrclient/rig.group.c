// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/rig.group.h>
#include <rrclient/database.h>
#include <string.h>
#include <stdio.h>

/* A stable ASCII identifier for RustyScript, independent of the Unicode
 * label and description. Collapsed separators never introduce dots. */
char *rr_rig_group_normalize(const char *text) {
   GString *out=g_string_new(NULL);
   gboolean separator=FALSE;
   for (const unsigned char *p=(const unsigned char *)(text ? text : "");*p;p++) {
      const unsigned char c=(unsigned char)g_ascii_tolower(*p);
      if (g_ascii_isalnum(c) && c<128) {
         if (separator && out->len && out->len<62) g_string_append_c(out,'_');
         separator=FALSE;
         if (out->len<63) g_string_append_c(out,(char)c);
      } else if (c=='_' || c=='.' || !g_ascii_isalnum(c)) {
         separator=TRUE;
      }
   }
   if (!out->len) g_string_append(out,"rig_group");
   if (g_ascii_isdigit(out->str[0])) g_string_prepend(out,"rig_");
   if (out->len>63) g_string_truncate(out,63);
   return g_string_free(out,FALSE);
}
static gboolean safe_name(const char *name) {
   if (!name || !*name || strlen(name)>63 ||
       !(g_ascii_islower(name[0]) || name[0]=='_')) return FALSE;
   for (const char *p=name;*p;p++)
      if (!g_ascii_islower(*p) && !g_ascii_isdigit(*p) && *p!='_')
         return FALSE;
   return TRUE;
}
static char *store_key(const char *profile) {
   if (!profile || !*profile || strlen(profile)>127) return NULL;
   char *hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,profile,-1);
   char *key=g_strconcat("server.audio.rig-groups.",hash,NULL);
   g_free(hash);
   return key;
}
static char *section_key(const char *uuid) {
   if (!uuid || !*uuid || strlen(uuid)>63) return NULL;
   char *hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,uuid,-1);
   char *section=g_strconcat("rig-",hash,NULL);
   g_free(hash);
   return section;
}
static GKeyFile *load_file(const char *profile) {
   GKeyFile *file=g_key_file_new();
   char *key=store_key(profile);
   if (!key) {g_key_file_unref(file);return NULL;}
   char *saved=rrclient_database_setting_get(key);
   if (saved && *saved && !g_key_file_load_from_data(file,saved,-1,G_KEY_FILE_NONE,NULL)) {
      g_free(saved);g_free(key);g_key_file_unref(file);
      return NULL; /* Malformed persisted state: never overwrite it. */
   }
   g_free(saved);g_free(key);
   return file;
}
static gboolean read_section(GKeyFile *file,const char *section,
                             rr_rig_group_info_t *out) {
   if (!file || !section || !out ||
       !g_key_file_has_group(file,section)) return FALSE;
   char *uuid=g_key_file_get_string(file,section,"uuid",NULL);
   char *name=g_key_file_get_string(file,section,"name",NULL);
   char *label=g_key_file_get_string(file,section,"label",NULL);
   char *description=g_key_file_get_string(file,section,"description",NULL);
   gboolean ok=uuid && *uuid && strlen(uuid)<sizeof(out->uuid) &&
      safe_name(name) && label && description &&
      strlen(label)<sizeof(out->label) &&
      strlen(description)<sizeof(out->description);
   if (ok) {
      memset(out,0,sizeof(*out));
      g_strlcpy(out->uuid,uuid,sizeof(out->uuid));
      g_strlcpy(out->name,name,sizeof(out->name));
      g_strlcpy(out->label,label,sizeof(out->label));
      g_strlcpy(out->description,description,sizeof(out->description));
   }
   g_free(uuid);g_free(name);g_free(label);g_free(description);
   return ok;
}
gboolean rr_rig_group_load(const char *profile,const char *uuid,
                           rr_rig_group_info_t *out) {
   if (!out) return FALSE;
   char *section=section_key(uuid);
   GKeyFile *file=load_file(profile);
   gboolean ok=section && file && read_section(file,section,out) &&
               !strcmp(out->uuid,uuid);
   g_free(section);
   if (file) g_key_file_unref(file);
   return ok;
}
GPtrArray *rr_rig_group_list(const char *profile) {
   GPtrArray *items=g_ptr_array_new_with_free_func(g_free);
   GKeyFile *file=load_file(profile);
   if (!file) return items;
   gsize count=0;
   gchar **groups=g_key_file_get_groups(file,&count);
   for (gsize i=0;i<count;i++) {
      rr_rig_group_info_t *info=g_new0(rr_rig_group_info_t,1);
      if (read_section(file,groups[i],info))
         g_ptr_array_add(items,info);
      else g_free(info);
   }
   g_strfreev(groups);g_key_file_unref(file);
   return items;
}
gboolean rr_rig_group_save(const char *profile,const rr_rig_group_info_t *info,
                           char *problem,size_t problem_size) {
   const char *why=NULL;
   if (!info) { if (problem && problem_size) g_snprintf(problem,problem_size,"%s","Missing group data"); return FALSE; }
   char *section=section_key(info->uuid),*key=store_key(profile);
   if (!section || !key) why="Invalid server profile or rig UUID";
   else if (!safe_name(info->name)) why="Name must use only lowercase letters, digits and underscores";
   else if (!g_utf8_validate(info->label,-1,NULL) ||
            !g_utf8_validate(info->description,-1,NULL)) why="Label and description must be valid UTF-8";
   else if (!*info->label) why="Enter a display label";
   if (!why) {
      GPtrArray *items=rr_rig_group_list(profile);
      for (guint i=0;i<items->len;i++) {
         rr_rig_group_info_t *old=g_ptr_array_index(items,i);
         if (strcmp(old->uuid,info->uuid)==0) continue;
         if (!strcmp(old->name,info->name)) {
            why="Another rig group already uses that script name";
            break;
         }
      }
      g_ptr_array_unref(items);
   }
   GKeyFile *file=why?NULL:load_file(profile);
   if (!file && !why) why="Could not parse stored group metadata";
   if (!why) {
      g_key_file_set_string(file,section,"uuid",info->uuid);
      g_key_file_set_string(file,section,"name",info->name);
      g_key_file_set_string(file,section,"label",info->label);
      g_key_file_set_string(file,section,"description",info->description);
      gchar *data=g_key_file_to_data(file,NULL,NULL);
      if (!rrclient_database_setting_set(key,data)) why="Failed to save rig group properties";
      g_free(data);
   }
   if (file) g_key_file_unref(file);
   g_free(section);g_free(key);
   if (problem && problem_size) g_snprintf(problem,problem_size,"%s",why?why:"");
   return why==NULL;
}
