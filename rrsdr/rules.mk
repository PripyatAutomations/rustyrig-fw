# Shared acquisition/DDC foundation, independent of either application's UI.
ifeq ($(USE_RTLSDR),true)
ifneq ($(OS),DARWIN)
ifeq ($(PLATFORM),posix)
rrsdr_objs := $(BUILD_DIR)/rrsdr/rtl.o $(BUILD_DIR)/rrsdr/slice.o $(BUILD_DIR)/rrsdr/graph.o
rrsdr_cflags := $(shell pkg-config --cflags librtlsdr)
rrsdr_libs := $(shell pkg-config --libs librtlsdr) -lliquid -lm -pthread
extra_clean += $(rrsdr_objs) bin/rrbridge-rtlsdr.so $(BUILD_DIR)/rrbridge/module.rtlsdr.o
bins += bin/rrbridge-rtlsdr.so bin/rrsdr
extra_clean += bin/rrsdr $(BUILD_DIR)/rrsdr/main.o $(BUILD_DIR)/rrsdr/owner.o
bin/rrsdr: $(rrsdr_objs) $(BUILD_DIR)/rrsdr/main.o $(BUILD_DIR)/rrsdr/owner.o
	@mkdir -p bin
	@$(CC) -o $@ $(filter %.o,$^) $(rrsdr_libs) $(MEDIA_LDFLAGS)
$(BUILD_DIR)/rrsdr/%.o: rrsdr/%.c rrsdr/rtl.h rrsdr/slice.h rrsdr/owner.h rrsdr/graph.h ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@$(CC) $(MEDIA_CFLAGS) $(rrsdr_cflags) -pthread -fPIC -c -o $@ $<
$(BUILD_DIR)/rrbridge/module.rtlsdr.o: rrbridge/module.rtlsdr.c rrsdr/rtl.h rrsdr/slice.h ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@$(CC) $(MEDIA_CFLAGS) -pthread -fPIC -c -o $@ $<
bin/rrbridge-rtlsdr.so: $(BUILD_DIR)/rrbridge/module.rtlsdr.o $(rrsdr_objs) ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@$(CC) $(LIB_LDFLAGS) -o $@ $(filter %.o,$^) -lrrprotocol -lrustyaxe $(rrsdr_libs) $(MEDIA_LDFLAGS)
endif
endif
endif

