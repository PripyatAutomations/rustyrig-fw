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
    unsigned creates,opens,autos,manuals;
} listener_fixture_t;
typedef struct {listener_fixture_t *state;const char *fn;} fixture_callback_t;
static rrs_value_t *fixture(rrs_vm_t *vm,int argc,
    const rrs_value_t *const args[],void *userdata) {
    (void)vm;
    const fixture_callback_t *cb=userdata;
    listener_fixture_t *f=cb->state;
    const char *fn=cb->fn;
    if(!strcmp(fn,"setting.get")) {
        assert(argc==1 && !strcmp(rrs_value_string(args[0]),"listener-routing.slot"));
        return f->slot[0]?rrs_string(f->slot):rrs_null();
    }
    if(!strcmp(fn,"setting.set")) {
        assert(argc==2 && !strcmp(rrs_value_string(args[0]),"listener-routing.slot"));
        if(rrs_value_type(args[1])==RRS_INT)
            snprintf(f->slot,sizeof(f->slot),"%lld",(long long)rrs_value_int(args[1]));
        else
            snprintf(f->slot,sizeof(f->slot),"%s",rrs_value_string(args[1]));
        return rrs_boolean(true);
    }
    if(!strcmp(fn,"routing.utility.state")) {
        assert(argc==1);
        const char *id=rrs_value_string(args[0]);
        if(!f->present || strcmp(id,"proc.utility.16"))return rrs_null();
        rrs_value_t *row=rrs_dictionary(),*kind=rrs_string("E");
        rrs_dict_put(row,"kind",kind);rrs_value_free(kind);
        return row;
    }
    if(!strcmp(fn,"routing.utility.create")) {
        assert(argc==3);
        assert(!strcmp(rrs_value_string(args[0]),"listener"));
        assert(rrs_value_int(args[1])==16);
        assert(rrs_value_int(args[2])==16000);
        assert(!f->present);
        f->present=true;f->creates++;
        return rrs_string("proc.utility.16");
    }
    if(!strcmp(fn,"routing.utility.open")) {
        assert(argc==1 && !strcmp(rrs_value_string(args[0]),"proc.utility.16"));
        f->opens++;return rrs_boolean(true);
    }
    if(!strcmp(fn,"routing.utility.set")) {
        assert(argc==3 && !strcmp(rrs_value_string(args[0]),"proc.utility.16"));
        assert(!strcmp(rrs_value_string(args[1]),"auto"));
        if(rrs_value_bool(args[2]))f->autos++;else f->manuals++;
        return rrs_boolean(true);
    }
    if(!strcmp(fn,"log.warn"))return rrs_null();
    assert(!"Unexpected RustyScript host invocation");
    return rrs_null();
}
static void invoke(rrs_vm_t *vm,rrscript_binding_kind_t context,const char *name,
                   const rrs_value_t *data) {
    if(!rrs_vm_invoke(vm,context,name,data)) {
        fprintf(stderr,"listener-routing.rrs: %s (%s)\n",
                name,rrs_vm_error(vm));
        abort();
    }
}
int main(void) {
    FILE *fp=fopen("doc/examples/scripts/listener-routing.rrs","rb");
    assert(fp);
    assert(!fseek(fp,0,SEEK_END));
    long n=ftell(fp);
    assert(n>0 && n<32768 && !fseek(fp,0,SEEK_SET));
    char *source=malloc((size_t)n+1);
    assert(source && fread(source,1,(size_t)n,fp)==(size_t)n);
    source[n]=0;fclose(fp);
    listener_fixture_t f={0};
    rrs_vm_t *vm=rrs_vm_new();
    assert(vm && rrs_vm_load(vm,source));
    free(source);
    const char *host[]={
        "setting.get","setting.set","routing.utility.state",
        "routing.utility.create","routing.utility.open","routing.utility.set",
        "log.warn"
    };
    fixture_callback_t callbacks[sizeof(host)/sizeof(*host)];
    for(size_t i=0;i<sizeof(host)/sizeof(*host);i++) {
        callbacks[i]=(fixture_callback_t){&f,host[i]};
        assert(rrs_vm_register_native(vm,host[i],fixture,&callbacks[i]));
    }
    rrs_value_t *ctx=rrs_dictionary();
    invoke(vm,RRSCRIPT_EVENT,"script.init",ctx);
    assert(f.creates==1 && f.present && !strcmp(f.slot,"16"));
    invoke(vm,RRSCRIPT_EVENT,"script.init",ctx);
    assert(f.creates==1); /* Startup replay never duplicates the block. */
    invoke(vm,RRSCRIPT_COMMAND,"/listener",NULL);
    assert(f.opens==1);
    invoke(vm,RRSCRIPT_COMMAND,"/listener-auto",NULL);
    invoke(vm,RRSCRIPT_COMMAND,"/listener-manual",NULL);
    assert(f.autos==1 && f.manuals==1);
    rrs_value_free(ctx);
    rrs_vm_free(vm);
    puts("PASS: RustyScript stereo listener autoload, idempotence and controls");
    return 0;
}
