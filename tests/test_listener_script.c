/* SPDX-License-Identifier: GPL-2.0-only
 * RustyScript autoload harness: fake only the client utility/setting host,
 * run the REAL interpreter, assert no unexpected audio/tx connections.
 */
#include <librustyscript/runtime.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef struct {
   bool present;
   char slot[8];
   unsigned creates, opens, autos, manuals;
} listener_fixture_t;
typedef struct {
   listener_fixture_t *state;
   const char *fn;
} fixture_callback_t;
static rrs_value_t *fixture(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *userdata) {
   (void)vm;
   const fixture_callback_t *cb = userdata;
   listener_fixture_t *f = cb->state;
   const char *fn = cb->fn;
   if (!strcmp(fn, "routing.utility.listener")) {
      assert(argc == 0);
      if (!f->present) {
         f->present = true;
         f->creates++;
         snprintf(f->slot, sizeof(f->slot), "16");
      }
      return rrs_string("proc.utility.16");
   }
   if (!strcmp(fn, "routing.utility.open")) {
      assert(argc == 1 && !strcmp(rrs_value_string(args[0]), "proc.utility.16"));
      f->opens++;
      return rrs_boolean(true);
   }
   if (!strcmp(fn, "routing.utility.set")) {
      assert(argc == 3 && !strcmp(rrs_value_string(args[0]), "proc.utility.16"));
      assert(!strcmp(rrs_value_string(args[1]), "auto"));
      if (rrs_value_bool(args[2])) {
         f->autos++;
      } else {
         f->manuals++;
      }
      return rrs_boolean(true);
   }
   assert(!"Unexpected RustyScript host invocation");
   return rrs_null();
}
static void invoke(rrs_vm_t *vm, rrscript_binding_kind_t context, const char *name, const rrs_value_t *data) {
   if (!rrs_vm_invoke(vm, context, name, data)) {
      fprintf(stderr, "listener-routing.rrs: %s (%s)\n", name, rrs_vm_error(vm));
      abort();
   }
}
int main(void) {
   FILE *fp = fopen("rrscripts/listener-routing.rrs", "rb");
   assert(fp);
   assert(!fseek(fp, 0, SEEK_END));
   long n = ftell(fp);
   assert(n > 0 && n < 32768 && !fseek(fp, 0, SEEK_SET));
   char *source = malloc((size_t)n + 1);
   assert(source && fread(source, 1, (size_t)n, fp) == (size_t)n);
   source[n] = 0;
   fclose(fp);
   listener_fixture_t f = {0};
   rrs_vm_t *vm = rrs_vm_new();
   assert(vm && rrs_vm_load(vm, source));
   free(source);
   const char *host[] = {"routing.utility.listener", "routing.utility.open", "routing.utility.set"};
   fixture_callback_t callbacks[sizeof(host) / sizeof(*host)];
   for (size_t i = 0; i < sizeof(host) / sizeof(*host); i++) {
      callbacks[i] = (fixture_callback_t){&f, host[i]};
      assert(rrs_vm_register_native(vm, host[i], fixture, &callbacks[i]));
   }
   rrs_value_t *ctx = rrs_dictionary();
   /* Startup and reload must not recreate a deliberately removed block. */
   assert(!rrs_vm_invoke(vm, RRSCRIPT_EVENT, "script.init", ctx));
   assert(strstr(rrs_vm_error(vm), "handler not registered"));
   assert(!f.creates && !f.present);
   invoke(vm, RRSCRIPT_COMMAND, "/listener", NULL);
   assert(f.creates == 1 && f.present && !strcmp(f.slot, "16"));
   assert(f.opens == 1);
   invoke(vm, RRSCRIPT_COMMAND, "/listener", NULL);
   assert(f.creates == 1 && f.opens == 2);
   f.present = false;
   assert(!rrs_vm_invoke(vm, RRSCRIPT_EVENT, "script.init", ctx));
   assert(!f.present && f.creates == 1);
   invoke(vm, RRSCRIPT_COMMAND, "/listener-auto", NULL);
   invoke(vm, RRSCRIPT_COMMAND, "/listener-manual", NULL);
   assert(f.autos == 1 && f.manuals == 1);
   rrs_value_free(ctx);
   rrs_vm_free(vm);
   /* Every autoload script must at least parse in the real VM. The
    * wire-sag command previously omitted a closing parenthesis, which
    * was only detected when the next event declaration was parsed. */
   fp = fopen("rrscripts/wire-sag.rrs", "rb");
   assert(fp);
   assert(!fseek(fp, 0, SEEK_END));
   n = ftell(fp);
   assert(n > 0 && n < 32768 && !fseek(fp, 0, SEEK_SET));
   source = malloc((size_t)n + 1);
   assert(source && fread(source, 1, (size_t)n, fp) == (size_t)n);
   source[n] = 0;
   fclose(fp);
   vm = rrs_vm_new();
   assert(vm);
   if (!rrs_vm_load(vm, source)) {
      fprintf(stderr, "wire-sag.rrs syntax: %s\n", rrs_vm_error(vm));
      abort();
   }
   free(source);
   rrs_vm_free(vm);
   puts("PASS: RustyScript stereo listener opt-in, deletion persistence and controls");
   return 0;
}
