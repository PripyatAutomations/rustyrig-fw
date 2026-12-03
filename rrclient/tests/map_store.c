// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/map.store.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <string.h>
static int count(sqlite3 *db,const char *sql) {
   sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(db,sql,-1,&q,NULL)==SQLITE_OK);
   assert(sqlite3_step(q)==SQLITE_ROW);
   int n=sqlite3_column_int(q,0);sqlite3_finalize(q);return n;
}
int main(int argc,char **argv) {
   assert(argc==2);
   rr_map_bounds_t a;
   assert(rr_map_grid_bounds("FN31",&a));
   assert(fabs(a.west-(-74.))<1e-9 && fabs(a.south-41.)<1e-9);
   assert(fabs(a.east-(-72.))<1e-9 && fabs(a.north-42.)<1e-9);
   assert(rr_map_grid_bounds("FN31pr",&a));
   assert(a.lat>41 && a.lat<42);
   assert(!rr_map_grid_bounds("ZZ99",&a));
   assert(!rr_map_grid_bounds("FN3",&a));
   assert(!rr_map_grid_bounds("FN31p!",&a));
   rr_map_grid_place_t named={0};
   assert(!rr_map_grid_place_lookup("INVALID",&named));
   assert(!named.country[0] && !named.region[0] && !named.place[0]);
   assert(rr_map_message_is_cq("CQ K1ABC FN31"));
   assert(rr_map_message_is_cq("cq dx K1ABC FN31"));
   assert(!rr_map_message_is_cq("K1ABC W1XYZ FN31"));
   assert(!rr_map_message_is_cq("KCQ1ABC FN31"));
   rr_map_store_t map={0};
   assert(rr_map_store_open(&map,argv[1]));
   assert(map.map && map.spots && map.map!=map.spots);
   assert(!rr_map_log_all_decodes(&map));
   assert(!rr_map_decode_add(&map,"test","ft8",14074000,"CQ K1ABC FN31",1733000000));
   assert(count(map.spots,"SELECT count(*) FROM raw_decodes")==0);
   assert(rr_map_set_log_all_decodes(&map,true));
   assert(rr_map_log_all_decodes(&map));
   assert(rr_map_decode_add(&map,"test","ft8",14074000,"CQ K1ABC FN31",1733000000));
   assert(count(map.spots,"SELECT count(*) FROM raw_decodes")==1);
   assert(rr_map_set_log_all_decodes(&map,false));
   assert(rr_map_spot_add(&map,"server/ttyMODEM0","ft8","K1ABC","FN31",
      14074000,"CQ K1ABC FN31",1733000000));
   assert(!rr_map_spot_add(&map,"server","ft8","K1ABC","NOT-A-GRID",
      0,"",1733000000));
   assert(rr_map_spot_add(&map,"server/ttyMODEM0","ft8","W1XYZ","FN31",
      14074000,"K1ABC W1XYZ FN31",1733000030));
   assert(count(map.spots,"SELECT count(*) FROM spots")==2);
   assert(count(map.spots,"SELECT count(*) FROM spots WHERE is_cq=1")==1);
   assert(count(map.spots,"SELECT count(*) FROM spots WHERE is_cq=0")==1);
   assert(count(map.map,"SELECT count(*) FROM rr_map_layers")==0);
   rr_map_store_close(&map);
   assert(rr_map_store_open(&map,argv[1]));
   assert(count(map.spots,"SELECT count(*) FROM spots")==2);
   rr_map_store_close(&map);
   /* Existing installations must retain old rows while adding CQ metadata. */
   char folder[1024],file[1100];
   snprintf(folder,sizeof(folder),"%s/legacy",argv[1]);
   assert(mkdir(folder,0700)==0);
   snprintf(file,sizeof(file),"%s/spots.sqlite3",folder);
   sqlite3 *legacy=NULL;
   assert(sqlite3_open(file,&legacy)==SQLITE_OK);
   assert(sqlite3_exec(legacy,
      "CREATE TABLE spots(id INTEGER PRIMARY KEY,received_at INTEGER NOT NULL,"
      "source TEXT NOT NULL,mode TEXT NOT NULL,callsign TEXT NOT NULL,"
      "grid TEXT NOT NULL,lat REAL NOT NULL,lon REAL NOT NULL,"
      "frequency_hz INTEGER NOT NULL DEFAULT 0,message TEXT NOT NULL DEFAULT '');"
      "INSERT INTO spots(received_at,source,mode,callsign,grid,lat,lon,"
      "frequency_hz,message) VALUES(1733000000,'test','ft8','K1ABC',"
      "'FN31',41.5,-73.0,14074000,'CQ K1ABC FN31');"
      "INSERT INTO spots(received_at,source,mode,callsign,grid,lat,lon,"
      "frequency_hz,message) VALUES(1733000001,'test','ft8','W1XYZ',"
      "'FN31',41.5,-73.0,14074000,'K1ABC W1XYZ FN31');",
      NULL,NULL,NULL)==SQLITE_OK);
   sqlite3_close(legacy);
   assert(rr_map_store_open(&map,folder));
   assert(count(map.spots,"SELECT count(*) FROM spots")==2);
   assert(count(map.spots,"SELECT count(*) FROM spots WHERE is_cq=1")==1);
   assert(count(map.spots,"SELECT count(*) FROM spots WHERE is_cq=0")==1);
   rr_map_store_close(&map);
   puts("PASS: separate offline map and spot databases, CQ migration, Maidenhead bounds");
   return 0;
}
