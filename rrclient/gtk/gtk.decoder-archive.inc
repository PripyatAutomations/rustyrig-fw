/* Receiver-side archive for reconstructed modem rasters.
 * Never accept an image filename from a worker or remote decoder. Only
 * locally reconstructed, completed GdkPixbufs may be written here. */
static void decoder_archive_token(const char *raw,char *out,size_t cap) {
   if(!cap)return;
   size_t j=0;
   for(const unsigned char *p=(const unsigned char *)(raw?raw:"");*p && j+1<cap;p++) {
      if(g_ascii_isalnum(*p) || *p=='-' || *p=='_')
         out[j++]=(char)*p;
      else if(j && out[j-1]!='_')out[j++]='_';
   }
   out[j]=0;
}
static void decoder_image_origin_capture(decode_image_origin_t *origin,
                                         const rr_local_modem_decode_t *d,
                                         const char *submode) {
   memset(origin,0,sizeof(*origin));
   if(!d)return;
   g_strlcpy(origin->source,d->source,sizeof(origin->source));
   g_strlcpy(origin->mode,submode?submode:d->mode,sizeof(origin->mode));
   origin->frequency_hz=d->frequency_hz;
   /* A PCM source identifier is NOT an authoritative site/grid locator.
    * These must remain unknown until routing graph provenance can identify
    * the site owning the actual upstream SDR. */
}
static gboolean decoder_archive_write(const gchar *bytes,gsize n,
                                      GError **error,gpointer user) {
   int fd=GPOINTER_TO_INT(user);
   while(n) {
      ssize_t w=write(fd,bytes,n);
      if(w<0 && errno==EINTR)continue;
      if(w<=0) {
         g_set_error(error,G_FILE_ERROR,g_file_error_from_errno(errno),
            "Could not write decoded image: %s",g_strerror(errno));
         return FALSE;
      }
      bytes+=w;n-=w;
   }
   return TRUE;
}
static void decoder_archive_image(const char *mode,const GdkPixbuf *pix,
                                  const decode_image_origin_t *origin) {
   if(!pix || !mode || !*mode || !origin)return;
   const char *home=g_get_home_dir();
   if(!home || !g_path_is_absolute(home))return;
   char family[32],submode[40],source[80],grid[20],site[80];
   decoder_archive_token(mode,family,sizeof(family));
   decoder_archive_token(origin->mode,submode,sizeof(submode));
   decoder_archive_token(origin->source,source,sizeof(source));
   decoder_archive_token(origin->grid,grid,sizeof(grid));
   decoder_archive_token(origin->site,site,sizeof(site));
   if(!*family)return;
   gchar *directory=g_build_filename(home,"rrfiles","Downloads",family,NULL);
   if(g_mkdir_with_parents(directory,0700)!=0) {
      g_warning("Decoder image archive directory unavailable: %s",directory);
      g_free(directory);return;
   }
   GDateTime *date=g_date_time_new_now_utc();
   gchar *timestamp=date?g_date_time_format(date,"%Y%m%dT%H%M%SZ"):NULL;
   if(date)g_date_time_unref(date);
   gchar *uuid=g_uuid_string_random();
   gchar *base=g_strdup_printf("%s_%s_%s%s%s%s%s%s%s_%s.png",
      timestamp?timestamp:"unknown-time",
      origin->frequency_hz?
         "rf":"rf-unknown", /* full precise Hz appended below */
      submode[0]?submode:family,
      *source?"_source-":"",*source?source:"",
      *grid?"_grid-":"",*grid?grid:"",
      *site?"_site-":"",*site?site:"",
      uuid?uuid:"unique");
   /* Filename includes exact RF frequency, never an audio carrier offset. */
   gchar *filename=g_strdup_printf("%s_%lluHz_%s",
      timestamp?timestamp:"unknown-time",
      (unsigned long long)origin->frequency_hz,base);
   gchar *path=g_build_filename(directory,filename,NULL);
   int fd=open(path,O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC|O_NOFOLLOW,0600);
   if(fd>=0) {
      GError *error=NULL;
      gboolean ok=gdk_pixbuf_save_to_callback((GdkPixbuf *)pix,
         decoder_archive_write,GINT_TO_POINTER(fd),"png",&error,NULL);
      if(close(fd)!=0)ok=FALSE;
      if(!ok) {
         unlink(path);
         g_warning("Decoder image not saved: %s",error?error->message:path);
      } else
         g_message("Saved %s image: %s (source %s; RF grid/site %s/%s)",
            family,path,*source?source:"unknown",
            *grid?grid:"unknown",*site?site:"unknown");
      g_clear_error(&error);
   } else g_warning("Unable to create decoder image %s: %s",path,g_strerror(errno));
   g_free(path);g_free(filename);g_free(base);
   g_free(uuid);g_free(timestamp);g_free(directory);
}
