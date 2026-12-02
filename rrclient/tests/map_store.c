// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/map.store.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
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
   puts("PASS: separate offline map and spot databases, Maidenhead bounds, persisted spots");
   return 0;
}
