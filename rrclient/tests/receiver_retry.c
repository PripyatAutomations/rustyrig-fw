// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the REAL directory access policies, not a duplicated test helper.
 * Link with --gc-sections to omit unrelated catalog/SQLite/runtime owners. */
#include <assert.h>
#include <stdio.h>
#include <rrclient/receiver.directory.h>

int main(void) {
   receiver_directory_entry_t r = {.driver = "kiwi", .url = "http://radio.invalid:8073", .ext_api = 1};
   assert(receiver_directory_entry_accessible(&r));
   assert(receiver_directory_entry_can_retry(&r));
   assert(receiver_directory_entry_listed_available(&r));
   /* A positive API allowance can still be limited compared with
    * total channel capacity. Hide it only in the default list filter;
    * explicit connection permission is a separate policy. */
   r.users_max = 8;
   r.ext_api = 4;
   assert(receiver_directory_entry_accessible(&r));
   assert(!receiver_directory_entry_listed_available(&r));
   r.ext_api = 8;
   assert(receiver_directory_entry_listed_available(&r));
   r.ext_api = 1;
   r.users_max = 0;
   r.offline = true;
   assert(!receiver_directory_entry_listed_available(&r));
   assert(!receiver_directory_entry_accessible(&r));
   assert(receiver_directory_entry_can_retry(&r));
   r.offline = false;
   r.local_state = "unreachable";
   assert(!receiver_directory_entry_listed_available(&r));
   assert(!receiver_directory_entry_accessible(&r));
   assert(receiver_directory_entry_can_retry(&r));
   r.local_state = "restricted";
   assert(!receiver_directory_entry_listed_available(&r));
   assert(!receiver_directory_entry_can_retry(&r));
   r.local_state = "unknown";
   assert(receiver_directory_entry_listed_available(&r));
   assert(receiver_directory_entry_accessible(&r));
   r.ext_api = 0;
   assert(!receiver_directory_entry_can_retry(&r));
   r.ext_api = -1;
   assert(!receiver_directory_entry_can_retry(&r));
   r.ext_api = 1;
   r.flagged = true;
   assert(!receiver_directory_entry_listed_available(&r));
   assert(!receiver_directory_entry_can_retry(&r));
   r.flagged = false;
   r.deleted = true;
   assert(!receiver_directory_entry_listed_available(&r));
   assert(!receiver_directory_entry_can_retry(&r));
   r.deleted = false;
   r.driver = "spyserver";
   assert(!receiver_directory_entry_can_retry(&r));
   r.manual = true;
   assert(receiver_directory_entry_can_retry(&r));
   puts("PASS: SDR availability hides API-limited/offline/flagged/marked entries; retry policy stays separate");
   return 0;
}
