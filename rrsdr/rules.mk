# Shared acquisition/DDC foundation, independent of either application's UI.
ifeq ($(USE_RTLSDR),true)
ifneq ($(OS),DARWIN)
ifeq ($(PLATFORM),posix)
rrsdr_objs := $(BUILD_DIR)/rrsdr/rtl.o $(BUILD_DIR)/rrsdr/slice.o $(BUILD_DIR)/rrsdr/graph.o $(BUILD_DIR)/rrsdr/waterfall.o
rrsdr_cflags := $(shell pkg-config --cflags librtlsdr)
rrsdr_libs := $(shell pkg-config --libs librtlsdr) -lliquid -lfftw3 -lm -pthread
extra_clean += $(rrsdr_objs) bin/rrbridge-rtlsdr.so $(BUILD_DIR)/rrbridge/module.rtlsdr.o
bins += bin/rrsdr
extra_clean += bin/rrsdr $(BUILD_DIR)/rrsdr/main.o $(BUILD_DIR)/rrsdr/owner.o
bin/rrsdr: $(rrsdr_objs) $(BUILD_DIR)/rrsdr/main.o $(BUILD_DIR)/rrsdr/owner.o
	@mkdir -p bin
	@echo "[link] $@"
	$(Q)$(CC) -o $@ $(filter %.o,$^) $(rrsdr_libs) $(MEDIA_LDFLAGS)
$(BUILD_DIR)/rrsdr/%.o: rrsdr/%.c rrsdr/rtl.h rrsdr/slice.h rrsdr/owner.h rrsdr/graph.h rrsdr/waterfall.h ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	$(Q)$(CC) $(MEDIA_CFLAGS) $(rrsdr_cflags) -pthread -fPIC -c -o $@ $<
endif
endif
endif

