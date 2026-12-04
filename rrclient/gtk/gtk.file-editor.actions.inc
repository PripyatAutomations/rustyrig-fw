/* Editor actions for RRS / CFG. Validation never executes a script.
 * Formatting changes only leading whitespace and is one GTK undo action. */
static gchar *editor_action_text(EditorContext *ctx) {
   GtkTextIter first,last;
   gtk_text_buffer_get_bounds(ctx->buffer,&first,&last);
   return gtk_text_buffer_get_text(ctx->buffer,&first,&last,FALSE);
}
static void editor_action_report(EditorContext *ctx,unsigned line,unsigned column,
                                 const char *message,gboolean error) {
   GtkWidget *label=ctx->action_status?ctx->action_status:ctx->syntax_status;
   if(label)gtk_label_set_text(GTK_LABEL(label),message);
   if(error && line) {
      GtkTextIter iter;
      gint count=gtk_text_buffer_get_line_count(ctx->buffer);
      gtk_text_buffer_get_iter_at_line(ctx->buffer,&iter,
         MIN((gint)line-1,MAX(0,count-1)));
      if(column>1)gtk_text_iter_forward_chars(&iter,
         MIN((gint)column-1,gtk_text_iter_get_chars_in_line(&iter)));
      gtk_text_buffer_place_cursor(ctx->buffer,&iter);
      gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(ctx->textview),&iter,
         0.25,FALSE,0,0);
      ctx->diagnostic_line=line;
      if(ctx->syntax_timeout) {
         g_source_remove(ctx->syntax_timeout);
         ctx->syntax_timeout=0;
      }
      editor_syntax_refresh(ctx);
   } else if(!error) {
      ctx->diagnostic_line=0;
      editor_syntax_schedule(ctx);
   }
}
/* Quoted strings and // or block comments are protected. Detect the first
 * invalid delimiter without interpreting or running any source expression. */
static gboolean editor_validate_delimiters(const char *s,unsigned *line,
                                            unsigned *column,char **reason) {
   GArray *stack=g_array_new(FALSE,FALSE,sizeof(char));
   unsigned row=1,col=1;
   gboolean block=FALSE,line_comment=FALSE;
   char quote=0;
   for(gsize i=0;s[i];i++) {
      char c=s[i],next=s[i+1];
      if(c=='\n') {
         if(quote) {
            *reason=g_strdup("Unterminated string literal");
            *line=row;*column=col;
            g_array_free(stack,TRUE);return FALSE;
         }
         row++;col=1;line_comment=FALSE;continue;
      }
      if(line_comment){col++;continue;}
      if(block) {
         if(c=='*' && next=='/'){block=FALSE;i++;col+=2;continue;}
         col++;continue;
      }
      if(quote) {
         if(c=='\\' && next){i++;col+=2;continue;}
         if(c==quote)quote=0;
         col++;continue;
      }
      if(c=='/' && next=='/') {line_comment=TRUE;i++;col+=2;continue;}
      if(c=='/' && next=='*') {block=TRUE;i++;col+=2;continue;}
      if(c=='"' || c=='\''){quote=c;col++;continue;}
      if(c=='('||c=='['||c=='{') {
         g_array_append_val(stack,c);
      } else if(c==')'||c==']'||c=='}') {
         char expected=c==')'?'(':c==']'?'[':'{';
         if(!stack->len || g_array_index(stack,char,stack->len-1)!=expected) {
            *line=row;*column=col;
            *reason=g_strdup_printf("Unmatched closing delimiter '%c'",c);
            g_array_free(stack,TRUE);return FALSE;
         }
         g_array_set_size(stack,stack->len-1);
      }
      col++;
   }
   if(quote || block || stack->len) {
      *line=row;*column=col;
      *reason=g_strdup(quote?"Unterminated string literal":
         block?"Unterminated block comment":"Unclosed opening delimiter");
      g_array_free(stack,TRUE);return FALSE;
   }
   g_array_free(stack,TRUE);return TRUE;
}
static gboolean editor_validate_cfg(const char *source,unsigned *line,
                                     unsigned *column,char **message) {
   gchar **lines=g_strsplit(source,"\n",-1);
   for(gsize i=0;lines[i];i++) {
      char *p=g_strstrip(lines[i]);
      if(!*p || *p=='#'||*p==';'||g_str_has_prefix(p,"//"))continue;
      if(*p=='!') {
         if(g_str_has_prefix(p,"!include") &&
            g_ascii_isspace(p[8]) && *g_strstrip(p+8))continue;
      } else if(*p=='[') {
         gsize n=strlen(p);
         if(n>2 && p[n-1]==']')continue;
      } else {
         const char *equal=strchr(p,'=');
         if(equal && equal!=p)continue;
      }
      *line=(unsigned)i+1;*column=1;
      *message=g_strdup("Expected [section], !include path, or key=value");
      g_strfreev(lines);return FALSE;
   }
   g_strfreev(lines);return TRUE;
}
static void editor_action_validate(GtkButton *button,gpointer userdata) {
   (void)button;
   EditorContext *ctx=userdata;
   if(!ctx || ctx->destroying)return;
   gchar *source=editor_action_text(ctx);
   if(!source)return;
   unsigned line=0,column=0;
   char *reason=NULL;
   gboolean ok=TRUE;
   if(ctx->syntax_cfg)ok=editor_validate_cfg(source,&line,&column,&reason);
   else if(ctx->syntax_rrs) {
      ok=editor_validate_delimiters(source,&line,&column,&reason);
#ifdef RR_HAVE_RUSTYSCRIPT
      if(ok) {
         rrscript_error_t diagnostic={0};
         if(rrscript_parse_registrations(source,editor_syntax_registration,
                                         NULL,&diagnostic)!=0) {
            ok=FALSE;line=diagnostic.line;column=diagnostic.column;
            reason=g_strdup(diagnostic.message);
         }
      }
#endif
   }
   if(ok) {
      editor_action_report(ctx,0,0,ctx->syntax_rrs?
         "Structure OK (expressions are not fully validated)":
         "Configuration structure OK",FALSE);
   } else {
      gchar *label=g_strdup_printf("%s:%u:%u: %s",
         ctx->filepath?ctx->filepath:"<buffer>",line,column,
         reason?reason:"Invalid syntax");
      editor_action_report(ctx,line,column,label,TRUE);
      g_free(label);
   }
   g_free(reason);g_free(source);
}
static gchar *editor_indent_rrs(const gchar *source) {
   gchar **lines=g_strsplit(source,"\n",-1);
   GString *out=g_string_new(NULL);
   int depth=0;
   gboolean block=FALSE;
   char quote=0;
   for(gsize row=0;lines[row];row++) {
      const char *line=lines[row];
      const char *p=line;
      while(*p==' '||*p=='\t')p++;
      gboolean protected_line=block||quote!=0;
      int closing=0;
      /* Closing braces at the start dedent; never treat those inside quotes
       * or block comments as program structure. */
      if(!protected_line) {
         const char *c=p;
         while(*c=='}' || *c==')' || *c==']') {
            if(*c=='}')closing++;
            c++;
            while(*c==' '||*c=='\t')c++;
         }
      }
      if(row)g_string_append_c(out,'\n');
      if(*p && !protected_line) {
         for(int j=0;j<MIN(64,MAX(0,depth-closing))*4;j++)
            g_string_append_c(out,' ');
         g_string_append(out,p);
      } else if(protected_line)g_string_append(out,line);
      /* Scan original contents to avoid changing the meaning of delimiters
       * or whitespace inside a literal or comment. */
      gboolean comment=FALSE;
      for(const char *c=line;*c;c++) {
         if(comment)break;
         if(block) {
            if(c[0]=='*' && c[1]=='/'){block=FALSE;c++;}
            continue;
         }
         if(quote) {
            if(*c=='\\' && c[1]){c++;continue;}
            if(*c==quote)quote=0;
            continue;
         }
         if(c[0]=='/' && c[1]=='/'){comment=TRUE;break;}
         if(c[0]=='/' && c[1]=='*'){block=TRUE;c++;continue;}
         if(*c=='"'||*c=='\''){quote=*c;continue;}
         if(*c=='{')depth=MIN(64,depth+1);
         else if(*c=='}')depth=MAX(0,depth-1);
      }
   }
   gchar *formatted=g_string_free(out,FALSE);
   g_strfreev(lines);
   return formatted;
}
static void editor_action_indent(GtkButton *button,gpointer userdata) {
   (void)button;
   EditorContext *ctx=userdata;
   if(!ctx || !ctx->syntax_rrs || ctx->destroying)return;
   gchar *source=editor_action_text(ctx);
   if(!source)return;
   gchar *formatted=editor_indent_rrs(source);
   if(g_strcmp0(source,formatted)) {
      GtkTextIter cursor;
      gtk_text_buffer_get_iter_at_mark(ctx->buffer,&cursor,
         gtk_text_buffer_get_insert(ctx->buffer));
      gint line=gtk_text_iter_get_line(&cursor);
      gint column=gtk_text_iter_get_line_offset(&cursor);
      gtk_text_buffer_begin_user_action(ctx->buffer);
      gtk_text_buffer_set_text(ctx->buffer,formatted,-1);
      GtkTextIter next;
      gtk_text_buffer_get_iter_at_line(ctx->buffer,&next,
         MIN(line,gtk_text_buffer_get_line_count(ctx->buffer)-1));
      gtk_text_iter_forward_chars(&next,
         MIN(column,gtk_text_iter_get_chars_in_line(&next)));
      gtk_text_buffer_place_cursor(ctx->buffer,&next);
      gtk_text_buffer_end_user_action(ctx->buffer);
   }
   editor_action_report(ctx,0,0,"Indentation updated (4 spaces per block)",FALSE);
   g_free(formatted);g_free(source);
}

/* Indent/unindent selected logical lines. Edits run bottom-up so all
 * original line indices stay valid and the whole operation is grouped.
 * Leave completion's key handler first so Tab still accepts a candidate. */
static gboolean editor_action_indent_selection(GtkWidget *view,
                                               GdkEventKey *event,gpointer data) {
   (void)view;
   EditorContext *ctx=data;
   if(!ctx || !(ctx->syntax_rrs || ctx->syntax_cfg) || ctx->destroying ||
      (event->state&(GDK_CONTROL_MASK|GDK_MOD1_MASK)) ||
      (event->keyval!=GDK_KEY_Tab && event->keyval!=GDK_KEY_ISO_Left_Tab))
      return FALSE;
   gboolean reverse=event->keyval==GDK_KEY_ISO_Left_Tab ||
      (event->state&GDK_SHIFT_MASK);
   GtkTextIter first,last;
   gboolean selected=gtk_text_buffer_get_selection_bounds(ctx->buffer,&first,&last);
   if(!selected && !reverse)return FALSE; /* ordinary Tab in a single line */
   if(!selected)gtk_text_buffer_get_iter_at_mark(ctx->buffer,&first,
      gtk_text_buffer_get_insert(ctx->buffer));
   if(!selected)last=first;
   gint start_line=gtk_text_iter_get_line(&first);
   gint end_line=gtk_text_iter_get_line(&last);
   /* Selecting to column 0 of the next line excludes that next line. */
   if(selected && end_line>start_line &&
      gtk_text_iter_starts_line(&last))end_line--;
   if(start_line>end_line)return FALSE;
   gint cursor_line=gtk_text_iter_get_line(&first);
   gint cursor_col=gtk_text_iter_get_line_offset(&first);
   gint cursor_removed=0;
   gtk_text_buffer_begin_user_action(ctx->buffer);
   for(gint line=end_line;line>=start_line;line--) {
      GtkTextIter begin;
      gtk_text_buffer_get_iter_at_line(ctx->buffer,&begin,line);
      if(reverse) {
         GtkTextIter stop=begin;
         gint spaces=0;
         if(gtk_text_iter_get_char(&stop)=='\t') {
            gtk_text_iter_forward_char(&stop);
         } else {
            while(spaces<4 && gtk_text_iter_get_char(&stop)==' ') {
               spaces++;
               gtk_text_iter_forward_char(&stop);
            }
         }
         if(!gtk_text_iter_equal(&begin,&stop)) {
            if(!selected)cursor_removed=gtk_text_iter_get_offset(&stop)-
               gtk_text_iter_get_offset(&begin);
            gtk_text_buffer_delete(ctx->buffer,&begin,&stop);
         }
      } else {
         gtk_text_buffer_insert(ctx->buffer,&begin,"    ",4);
      }
   }
   if(selected) {
      GtkTextIter selection_start,selection_end;
      gtk_text_buffer_get_iter_at_line(ctx->buffer,&selection_start,start_line);
      gtk_text_buffer_get_iter_at_line(ctx->buffer,&selection_end,end_line);
      gtk_text_iter_forward_to_line_end(&selection_end);
      gtk_text_buffer_select_range(ctx->buffer,&selection_end,&selection_start);
   } else {
      GtkTextIter current;
      gtk_text_buffer_get_iter_at_line(ctx->buffer,&current,cursor_line);
      gtk_text_iter_forward_chars(&current,MIN(MAX(0,cursor_col-cursor_removed),
         gtk_text_iter_get_chars_in_line(&current)));
      gtk_text_buffer_place_cursor(ctx->buffer,&current);
   }
   gtk_text_buffer_end_user_action(ctx->buffer);
   return TRUE;
}
