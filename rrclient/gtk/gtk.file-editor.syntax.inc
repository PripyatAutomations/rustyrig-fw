/* Lightweight syntax highlighting for the file editor; GTK3 only.
 * Error shading is lexical/delimiter-level, not a RustyScript parse result. */
static void editor_syntax_range(EditorContext *ctx,const char *tag,const char *s,
                                gsize a,gsize b) {
   GtkTextIter i,j;
   gint start=(gint)g_utf8_pointer_to_offset(s,s+a);
   gint end=(gint)g_utf8_pointer_to_offset(s,s+b);
   gtk_text_buffer_get_iter_at_offset(ctx->buffer,&i,start);
   gtk_text_buffer_get_iter_at_offset(ctx->buffer,&j,end);
   gtk_text_buffer_apply_tag_by_name(ctx->buffer,tag,&i,&j);
}
static void editor_syntax_error(EditorContext *ctx,const char *s,gsize a,gsize b) {
   editor_syntax_range(ctx,"rr-invalid",s,a,b);
}
#ifdef RR_HAVE_RUSTYSCRIPT
/* Registration-only parse. Deliberately never invokes a handler or native.
 * Body expressions are validated by the runtime when actually executed. */
static int editor_syntax_registration(const rrscript_binding_t *binding,void *user) {
   (void)binding;(void)user;
   return 0;
}
#endif
static gboolean editor_syntax_refresh(gpointer data) {
   EditorContext *ctx=data;
   ctx->syntax_timeout=0;
   if(ctx->destroying || !ctx->buffer)return G_SOURCE_REMOVE;
   GtkTextIter a,b;
   gtk_text_buffer_get_bounds(ctx->buffer,&a,&b);
   gtk_text_buffer_remove_all_tags(ctx->buffer,&a,&b);
   gchar *s=gtk_text_buffer_get_text(ctx->buffer,&a,&b,FALSE);
   if(!s)return G_SOURCE_REMOVE;
   gsize n=strlen(s);
   /* A stack is only used for RustyScript, where brackets are grammar. */
   gsize *opens=ctx->syntax_rrs ? g_new(gsize,n+1):NULL;
   char *brackets=ctx->syntax_rrs ? g_new(char,n+1):NULL;
   gsize depth=0;
   for(gsize p=0;p<n;) {
      gsize start=p;
      if(s[p]=='\n' || g_ascii_isspace(s[p])) {p++;continue;}
      if((s[p]=='/' && p+1<n && s[p+1]=='/') ||
         (ctx->syntax_cfg && (s[p]=='#' || s[p]==';'))) {
         while(p<n && s[p]!='\n')p++;
         editor_syntax_range(ctx,"rr-comment",s,start,p);
         continue;
      }
      if(s[p]=='"' || (ctx->syntax_rrs && s[p]=='\'')) {
         char quote=s[p++];
         gboolean closed=FALSE;
         while(p<n && s[p]!='\n') {
            if(s[p]=='\\' && p+1<n) {p+=2;continue;}
            if(s[p++]==quote) {closed=TRUE;break;}
         }
         editor_syntax_range(ctx,"rr-string",s,start,p);
         if(!closed && ctx->syntax_rrs)editor_syntax_error(ctx,s,start,p);
         continue;
      }
      if(ctx->syntax_rrs && strchr("([{",s[p])) {
         opens[depth]=p;brackets[depth++]=s[p];p++;continue;
      }
      if(ctx->syntax_rrs && strchr(")]}",s[p])) {
         char expected=s[p]==')'?'(':s[p]==']'?'[':'{';
         if(!depth || brackets[depth-1]!=expected)
            editor_syntax_error(ctx,s,p,p+1);
         else depth--;
         p++;continue;
      }
      if(g_ascii_isdigit(s[p]) && (p==0 || !g_ascii_isalnum(s[p-1]))) {
         while(p<n && (g_ascii_isalnum(s[p]) || s[p]=='.' || s[p]=='_'))p++;
         editor_syntax_range(ctx,"rr-number",s,start,p);
         continue;
      }
      if(g_ascii_isalpha(s[p]) || s[p]=='_') {
         while(p<n && (g_ascii_isalnum(s[p]) || s[p]=='_' ||
               (ctx->syntax_cfg && (s[p]=='-' || s[p]=='.'))))p++;
         if(ctx->syntax_rrs) {
            static const char *words[]={"event","script","if","else","while",
              "for","return","void","auto","int","float","bool","char",
              "string","dict","array","null","true","false","break","continue",NULL};
            for(unsigned k=0;words[k];k++)
               if(strlen(words[k])==p-start && !strncmp(s+start,words[k],p-start)) {
                  editor_syntax_range(ctx,"rr-keyword",s,start,p);break;
               }
         } else if(ctx->syntax_cfg) {
            gsize q=p;
            while(q<n && (s[q]==' ' || s[q]=='\t'))q++;
            if(q<n && s[q]=='=')editor_syntax_range(ctx,"rr-keyword",s,start,p);
         }
         continue;
      }
      p++;
   }
   while(depth) {
      gsize pos=opens[--depth];
      editor_syntax_error(ctx,s,pos,pos+1);
   }
   if(ctx->diagnostic_line && ctx->diagnostic_line <=
      (unsigned)gtk_text_buffer_get_line_count(ctx->buffer)) {
      GtkTextIter first,last;
      gtk_text_buffer_get_iter_at_line(ctx->buffer,&first,
         (gint)ctx->diagnostic_line-1);
      last=first;
      gtk_text_iter_forward_to_line_end(&last);
      if(gtk_text_iter_equal(&first,&last) && !gtk_text_iter_is_end(&last))
         gtk_text_iter_forward_char(&last);
      gtk_text_buffer_apply_tag_by_name(ctx->buffer,"rr-diagnostic",&first,&last);
   }
#ifdef RR_HAVE_RUSTYSCRIPT
   if(ctx->syntax_rrs) {
      rrscript_error_t error={0};
      if(rrscript_parse_registrations(s,editor_syntax_registration,NULL,
                                     &error)!=0) {
         if(error.line>0 && error.line<=(unsigned)
            gtk_text_buffer_get_line_count(ctx->buffer)) {
            GtkTextIter line_start,line_end;
            gtk_text_buffer_get_iter_at_line(ctx->buffer,&line_start,
               (gint)error.line-1);
            line_end=line_start;
            gtk_text_iter_forward_to_line_end(&line_end);
            gtk_text_buffer_apply_tag_by_name(ctx->buffer,
               "rr-parse-error",&line_start,&line_end);
         }
         if(ctx->syntax_status) {
            gchar *status=g_strdup_printf("Line %u:%u — %s",
               error.line,error.column,error.message);
            gtk_label_set_text(GTK_LABEL(ctx->syntax_status),status);
            g_free(status);
         }
      } else if(ctx->syntax_status)
         gtk_label_set_text(GTK_LABEL(ctx->syntax_status),
            "Structure OK — runtime expressions are checked when executed");
   }
#endif
   g_free(opens);g_free(brackets);g_free(s);
   return G_SOURCE_REMOVE;
}
static void editor_syntax_schedule(EditorContext *ctx) {
   if(!(ctx->syntax_rrs || ctx->syntax_cfg) || ctx->syntax_timeout)return;
   ctx->syntax_timeout=g_timeout_add(180,editor_syntax_refresh,ctx);
}
static void editor_syntax_init(EditorContext *ctx) {
   ctx->syntax_rrs=g_str_has_suffix(ctx->filepath,".rrs");
   ctx->syntax_cfg=g_str_has_suffix(ctx->filepath,".cfg");
   if(!(ctx->syntax_rrs || ctx->syntax_cfg))return;
   GtkTextTagTable *table=gtk_text_buffer_get_tag_table(ctx->buffer);
   (void)table;
   gtk_text_buffer_create_tag(ctx->buffer,"rr-keyword",
                              "foreground","#648cc8","weight",PANGO_WEIGHT_BOLD,NULL);
   gtk_text_buffer_create_tag(ctx->buffer,"rr-comment",
                              "foreground","#78917a","style",PANGO_STYLE_ITALIC,NULL);
   gtk_text_buffer_create_tag(ctx->buffer,"rr-string",
                              "foreground","#b28250",NULL);
   gtk_text_buffer_create_tag(ctx->buffer,"rr-number",
                              "foreground","#9b79bb",NULL);
   gtk_text_buffer_create_tag(ctx->buffer,"rr-invalid",
                              "background","#a53b46","foreground","#ffffff",NULL);
   gtk_text_buffer_create_tag(ctx->buffer,"rr-diagnostic",
                              "paragraph-background","#71363c",NULL);
   gtk_text_buffer_create_tag(ctx->buffer,"rr-parse-error",
                              "paragraph-background","#86454a",NULL);
   gtk_text_view_set_monospace(GTK_TEXT_VIEW(ctx->textview),TRUE);
   editor_syntax_schedule(ctx);
}
