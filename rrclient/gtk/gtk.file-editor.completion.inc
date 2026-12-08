/* GTK3 editor completion. Uses registered config definitions and a curated
 * RustyScript API list; never evaluates code or modifies files until selected. */
static const char *const rrs_completions[] = {
   "event","script","if","else","while","return","break","continue",
   "const","void","auto","int","float","bool","char","string","dict","widget",
   "array","null","true","false",
   "breakpoint","log.info","log.warn","ui.panel","ui.dialog","ui.message",
   "ui.add","ui.pack","ui.widget.get","ui.widget.create","ui.window.create",
   "ui.column.create","ui.row.create","ui.button.create","ui.entry.create",
   "ui.bind","ui.root","ui.shrinkwrap","ui.show","ui.hide",
   "widget.pack","widget.show","widget.hide","widget.destroy","widget.set","widget.val",
   "ui.destroy","ui.set","ui.val","ui.place","ui.size","ui.zoom",
   "ui.opacity","ui.edit","control.val","control.set",
   "event.id","event.kind","event.value","event.shift","event.ctrl",
   "event.alt","event.button","event.count","event.answer",
   "file.read","file.write","file.append","file.exists","file.list",
   "file.rename","file.remove","file.mkdir","file.rmdir","file.copy",
   "state.use","state.get","state.set","state.keys",
   "debug.scripts","debug.state","debug.keys","debug.namespaces","debug.trace",
   "string.str","string.regex","net.http.fetch","net.http.post",
   "timer.after","timer.every",NULL
};
static void editor_completion_add(EditorContext *,const char *,const char *,guint *,const char *);
/* Mask comments and string contents while retaining offsets/newlines. This
 * avoids completing declarations embedded in comments or quoted literals. */
static gchar *editor_completion_code_mask(const gchar *source) {
   gchar *mask=g_strdup(source);
   enum { NORMAL, LINE_COMMENT, BLOCK_COMMENT, STRING } state=NORMAL;
   char quote=0;
   for(gsize i=0;mask[i];i++) {
      char c=source[i],next=source[i+1];
      if(state==NORMAL) {
         if(c=='/' && next=='/') { mask[i]=' ';state=LINE_COMMENT;continue; }
         if(c=='/' && next=='*') { mask[i]=' ';state=BLOCK_COMMENT;continue; }
         if(c=='#') {mask[i]=' ';state=LINE_COMMENT;continue;}
         if(c=='"' || c=='\'') {mask[i]=' ';quote=c;state=STRING;continue;}
         continue;
      }
      if(c!='\n')mask[i]=' ';
      if(state==LINE_COMMENT && c=='\n')state=NORMAL;
      else if(state==BLOCK_COMMENT && c=='*' && next=='/') {
         if(next)mask[++i]=' ';
         state=NORMAL;
      } else if(state==STRING) {
         if(c=='\\' && next) {if(next!='\n')mask[++i]=' ';continue;}
         if(c==quote)state=NORMAL;
      }
   }
   return mask;
}
static gboolean editor_completion_in_code(const gchar *source,gint offset) {
   gchar *mask=editor_completion_code_mask(source);
   gsize n=strlen(mask);
   gboolean valid=offset>=0 && (gsize)offset<=n &&
      ((gsize)offset==n || mask[offset]!=' ' || source[offset]==' ');
   /* Whitespace is valid only outside a masked comment or string. */
   if(valid && offset>0 && mask[offset-1]==' ' &&
      source[offset-1]!=' ' && source[offset-1]!='\t' &&
      source[offset-1]!='\n')valid=FALSE;
   g_free(mask);
   return valid;
}
/* Source symbols are only inferred, never executed. Captures typed variables
 * declared earlier than the caret and function definitions anywhere in file. */
static void editor_completion_source_symbols(EditorContext *ctx,
      const char *prefix,guint *count) {
   GtkTextIter first,last,cursor;
   gtk_text_buffer_get_bounds(ctx->buffer,&first,&last);
   gtk_text_buffer_get_iter_at_mark(ctx->buffer,&cursor,
      gtk_text_buffer_get_insert(ctx->buffer));
   gchar *source=gtk_text_buffer_get_text(ctx->buffer,&first,&last,FALSE);
   if(!source)return;
   gchar *mask=editor_completion_code_mask(source);
   gsize cursor_byte=(gsize)(g_utf8_offset_to_pointer(source,
      gtk_text_iter_get_offset(&cursor))-source);
   const char *patterns[]={
      "\\b(?:void|auto|int|float|bool|char|string|dict|array)\\s+([A-Za-z_][A-Za-z_0-9]*)\\s*\\(([^()\\n]*)\\)\\s*\\{",
      "\\b(?:const\\s+)?(?:auto|int|float|bool|char|string|dict|array)\\s+([A-Za-z_][A-Za-z_0-9]*)\\b"
   };
   GHashTable *seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
   for(guint pass=0;pass<2;pass++) {
      GError *error=NULL;
      GRegex *re=g_regex_new(patterns[pass],G_REGEX_MULTILINE,0,&error);
      if(!re) {g_clear_error(&error);continue;}
      GMatchInfo *info=NULL;
      g_regex_match(re,mask,0,&info);
      while(g_match_info_matches(info) && *count<40) {
         gint at=0,end=0;
         g_match_info_fetch_pos(info,1,&at,&end);
         gchar *name=g_match_info_fetch(info,1);
         if(name && (pass==0 || (gsize)at<cursor_byte)) {
            gboolean declaration=TRUE;
            if(pass==1) {
               /* A function name is not a variable. */
               const char *p=mask+end;
               while(*p==' '||*p=='\t')p++;
               if(*p=='(')declaration=FALSE;
            }
            if(declaration && !g_hash_table_contains(seen,name)) {
               gchar *detail=NULL;
               if(pass==0) {
                  gchar *args=g_match_info_fetch(info,2);
                  detail=g_strdup_printf("%s(%s)",name,args?args:"");
                  g_free(args);
               }
               editor_completion_add(ctx,name,prefix,count,detail);
               g_hash_table_add(seen,g_strdup(name));
               g_free(detail);
            }
         }
         g_free(name);
         if(!g_match_info_next(info,&error))break;
      }
      g_match_info_free(info);
      g_regex_unref(re);
      g_clear_error(&error);
   }
   g_hash_table_destroy(seen);
   g_free(mask);
   g_free(source);
}
static gboolean editor_completion_character(gunichar c,gboolean cfg) {
   return g_unichar_isalnum(c)||c=='_'||c=='.'||(cfg&&c=='-');
}
static gchar *editor_completion_prefix(EditorContext *ctx,GtkTextIter *begin) {
   GtkTextIter pos;
   GtkTextMark *mark=gtk_text_buffer_get_insert(ctx->buffer);
   gtk_text_buffer_get_iter_at_mark(ctx->buffer,&pos,mark);
   *begin=pos;
   while(!gtk_text_iter_starts_line(begin)) {
      GtkTextIter previous=*begin;
      if(!gtk_text_iter_backward_char(&previous))break;
      if(!editor_completion_character(gtk_text_iter_get_char(&previous),ctx->syntax_cfg))
         break;
      *begin=previous;
   }
   return gtk_text_buffer_get_text(ctx->buffer,begin,&pos,FALSE);
}
static void editor_completion_close(EditorContext *ctx) {
   if(ctx->completion_popover)
      gtk_popover_popdown(GTK_POPOVER(ctx->completion_popover));
}
static void editor_completion_insert(EditorContext *ctx,const char *choice) {
   if(!choice)return;
   GtkTextIter start,end;
   gchar *prefix=editor_completion_prefix(ctx,&start);
   if(!prefix){return;}
   gtk_text_buffer_get_iter_at_mark(ctx->buffer,&end,
      gtk_text_buffer_get_insert(ctx->buffer));
   editor_completion_close(ctx);
   gtk_text_buffer_begin_user_action(ctx->buffer);
   gtk_text_buffer_delete(ctx->buffer,&start,&end);
   gtk_text_buffer_insert(ctx->buffer,&start,choice,-1);
   gtk_text_buffer_end_user_action(ctx->buffer);
   gtk_widget_grab_focus(ctx->textview);
   g_free(prefix);
}
static void editor_completion_row_activated(GtkListBox *box,
      GtkListBoxRow *row,gpointer user) {
   (void)box;
   EditorContext *ctx=user;
   const char *choice=g_object_get_data(G_OBJECT(row),"completion-choice");
   editor_completion_insert(ctx,choice);
}
static gboolean editor_completion_apply_selected(EditorContext *ctx) {
   if(!ctx->completion_popover ||
      !gtk_widget_get_visible(ctx->completion_popover))return FALSE;
   GtkListBoxRow *row=gtk_list_box_get_selected_row(
      GTK_LIST_BOX(ctx->completion_list));
   if(!row)return FALSE;
   editor_completion_row_activated(GTK_LIST_BOX(ctx->completion_list),row,ctx);
   return TRUE;
}
static void editor_completion_add(EditorContext *ctx,const char *candidate,
      const char *prefix,guint *count,const char *detail) {
   if(!candidate || *count>=40 || !g_str_has_prefix(candidate,prefix) ||
      !strcmp(candidate,prefix))return;
   GtkWidget *row=gtk_list_box_row_new();
   GtkWidget *label=gtk_label_new(candidate);
   gtk_label_set_xalign(GTK_LABEL(label),0);
   gtk_widget_set_margin_start(label,8);
   gtk_widget_set_margin_end(label,8);
   gtk_widget_set_margin_top(label,2);
   gtk_widget_set_margin_bottom(label,2);
   gtk_container_add(GTK_CONTAINER(row),label);
   if(detail)gtk_widget_set_tooltip_text(row,detail);
   g_object_set_data_full(G_OBJECT(row),"completion-choice",
      g_strdup(candidate),g_free);
   gtk_container_add(GTK_CONTAINER(ctx->completion_list),row);
   (*count)++;
}
static void editor_completion_show(EditorContext *ctx,gboolean explicit) {
   if(!ctx->syntax_rrs && !ctx->syntax_cfg)return;
   GtkTextIter start,at;
   gchar *prefix=editor_completion_prefix(ctx,&start);
   if(!prefix)return;
   if(!explicit && strlen(prefix)<2){g_free(prefix);return;}
   if(ctx->syntax_rrs) {
      GtkTextIter start_file,end_file,caret;
      gtk_text_buffer_get_bounds(ctx->buffer,&start_file,&end_file);
      gtk_text_buffer_get_iter_at_mark(ctx->buffer,&caret,
         gtk_text_buffer_get_insert(ctx->buffer));
      gchar *source=gtk_text_buffer_get_text(ctx->buffer,
         &start_file,&end_file,FALSE);
      if(source) {
         gint bytes=(gint)(g_utf8_offset_to_pointer(source,
            gtk_text_iter_get_offset(&caret))-source);
         gboolean code=editor_completion_in_code(source,bytes);
         g_free(source);
         if(!code){editor_completion_close(ctx);g_free(prefix);return;}
      }
   }
   if(!ctx->completion_popover) {
      ctx->completion_popover=gtk_popover_new(ctx->textview);
      gtk_popover_set_modal(GTK_POPOVER(ctx->completion_popover),FALSE);
      gtk_popover_set_position(GTK_POPOVER(ctx->completion_popover),GTK_POS_BOTTOM);
      GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
      gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
         GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
      gtk_widget_set_size_request(scroll,320,220);
      ctx->completion_list=gtk_list_box_new();
      gtk_list_box_set_selection_mode(GTK_LIST_BOX(ctx->completion_list),
         GTK_SELECTION_SINGLE);
      gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(ctx->completion_list),
         TRUE);
      gtk_container_add(GTK_CONTAINER(scroll),ctx->completion_list);
      gtk_container_add(GTK_CONTAINER(ctx->completion_popover),scroll);
      g_signal_connect(ctx->completion_list,"row-activated",
         G_CALLBACK(editor_completion_row_activated),ctx);
   }
   GList *rows=gtk_container_get_children(GTK_CONTAINER(ctx->completion_list));
   for(GList *p=rows;p;p=p->next)gtk_widget_destroy(GTK_WIDGET(p->data));
   g_list_free(rows);
   guint count=0;
   if(ctx->syntax_rrs) {
      /* Local symbols win the limited popup slots over generic keywords. */
      editor_completion_source_symbols(ctx,prefix,&count);
      for(size_t i=0;rrs_completions[i];i++)
         editor_completion_add(ctx,rrs_completions[i],prefix,&count,NULL);
   } else {
      for(size_t i=0;defcfg[i].key;i++) {
         if(g_str_has_prefix(defcfg[i].key,"pipeline:"))continue;
         editor_completion_add(ctx,defcfg[i].key,prefix,&count,defcfg[i].help);
      }
   }
   if(count) {
      gtk_text_buffer_get_iter_at_mark(ctx->buffer,&at,
         gtk_text_buffer_get_insert(ctx->buffer));
      GdkRectangle rect;
      gtk_text_view_get_iter_location(GTK_TEXT_VIEW(ctx->textview),&at,&rect);
      gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(ctx->textview),
         GTK_TEXT_WINDOW_WIDGET,rect.x,rect.y,&rect.x,&rect.y);
      gtk_popover_set_pointing_to(GTK_POPOVER(ctx->completion_popover),&rect);
      gtk_widget_show_all(ctx->completion_popover);
      gtk_popover_popup(GTK_POPOVER(ctx->completion_popover));
      GtkListBoxRow *first=gtk_list_box_get_row_at_index(
         GTK_LIST_BOX(ctx->completion_list),0);
      if(first)gtk_list_box_select_row(GTK_LIST_BOX(ctx->completion_list),first);
   } else editor_completion_close(ctx);
   g_free(prefix);
}
/* Show the declaration signature while typing an argument list. This only
 * recognizes user-defined function declarations, not arbitrary expressions. */
static void editor_completion_signature(EditorContext *ctx) {
   if(!ctx->signature_status || !ctx->syntax_rrs)return;
   GtkTextIter first,last,caret;
   gtk_text_buffer_get_bounds(ctx->buffer,&first,&last);
   gtk_text_buffer_get_iter_at_mark(ctx->buffer,&caret,
      gtk_text_buffer_get_insert(ctx->buffer));
   gchar *source=gtk_text_buffer_get_text(ctx->buffer,&first,&last,FALSE);
   if(!source)return;
   gchar *masked=editor_completion_code_mask(source);
   gsize pos=(gsize)(g_utf8_offset_to_pointer(source,
      gtk_text_iter_get_offset(&caret))-source);
   gssize opening=-1;
   gint depth=0;
   for(gssize i=(gssize)pos-1;i>=0;i--) {
      if(masked[i]==')')depth++;
      else if(masked[i]=='(') {
         if(depth==0){opening=i;break;}
         depth--;
      }
   }
   gchar *name=NULL;
   if(opening>0) {
      gssize end=opening;
      while(end>0 && g_ascii_isspace(masked[end-1]))end--;
      gssize start=end;
      while(start>0 && (g_ascii_isalnum(masked[start-1]) ||
             masked[start-1]=='_'))start--;
      if(start<end)name=g_strndup(masked+start,(gsize)(end-start));
   }
   gchar *signature=NULL;
   if(name) {
      GRegex *re=g_regex_new(
         "\\b(?:void|auto|int|float|bool|char|string|dict|array)\\s+"
         "([A-Za-z_][A-Za-z_0-9]*)\\s*\\(([^()\\n]*)\\)\\s*\\{",
         G_REGEX_MULTILINE,0,NULL);
      GMatchInfo *info=NULL;
      g_regex_match(re,masked,0,&info);
      while(g_match_info_matches(info)) {
         gchar *symbol=g_match_info_fetch(info,1);
         if(!g_strcmp0(symbol,name)) {
            gint a=0,b=0;
            g_match_info_fetch_pos(info,2,&a,&b);
            gchar *parameters=g_strndup(source+a,(gsize)(b-a));
            signature=g_strdup_printf("%s(%s)",name,parameters);
            g_free(parameters);g_free(symbol);
            break;
         }
         g_free(symbol);
         if(!g_match_info_next(info,NULL))break;
      }
      g_match_info_free(info);
      g_regex_unref(re);
   }
   gtk_label_set_text(GTK_LABEL(ctx->signature_status),
      signature?signature:"");
   g_free(signature);g_free(name);g_free(masked);g_free(source);
}
/* After typing a member separator, offer names without an extra shortcut. */
static gboolean editor_completion_key_released(GtkWidget *view,
      GdkEventKey *event,gpointer data) {
   (void)view;
   EditorContext *ctx=data;
   if(ctx->syntax_rrs && event->keyval==GDK_KEY_period &&
      !(event->state&(GDK_CONTROL_MASK|GDK_MOD1_MASK)))
      editor_completion_show(ctx,FALSE);
   if(ctx->syntax_rrs && (event->keyval==GDK_KEY_parenleft ||
      event->keyval==GDK_KEY_parenright || event->keyval==GDK_KEY_comma))
      editor_completion_signature(ctx);
   return FALSE;
}
static gboolean editor_completion_key(GtkWidget *view,GdkEventKey *event,
      gpointer data) {
   (void)view;
   EditorContext *ctx=data;
   if((event->state&GDK_CONTROL_MASK) && event->keyval==GDK_KEY_space) {
      editor_completion_show(ctx,TRUE);
      return TRUE;
   }
   if(!ctx->completion_popover ||
      !gtk_widget_get_visible(ctx->completion_popover))return FALSE;
   if(event->keyval==GDK_KEY_Escape) {
      editor_completion_close(ctx);return TRUE;
   }
   if(event->keyval==GDK_KEY_Tab || event->keyval==GDK_KEY_Return ||
      event->keyval==GDK_KEY_KP_Enter)
      return editor_completion_apply_selected(ctx);
   if(event->keyval==GDK_KEY_Down || event->keyval==GDK_KEY_Up) {
      GtkListBox *list=GTK_LIST_BOX(ctx->completion_list);
      GtkListBoxRow *row=gtk_list_box_get_selected_row(list);
      gint index=row?gtk_list_box_row_get_index(row):0;
      index+=event->keyval==GDK_KEY_Down?1:-1;
      GtkListBoxRow *next=gtk_list_box_get_row_at_index(list,MAX(0,index));
      if(next)gtk_list_box_select_row(list,next);
      return TRUE;
   }
   return FALSE;
}
