# KiwiSDR sound/control and waterfall use RustyAxe's native OpenSSL/wslay
# rr_transport client. No Mongoose transport exists in this bridge.
ifneq ($(OS),DARWIN)
ifeq (${PLATFORM},posix)
rrbridge_modules := bin/rrbridge-kiwi.so bin/rrbridge-openwebrx.so
bins += ${rrbridge_modules}
extra_clean += ${BUILD_DIR}/rrbridge/module.kiwi.o ${rrbridge_modules}
${BUILD_DIR}/rrbridge/module.kiwi.o: rrbridge/module.kiwi.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@${CC} ${MEDIA_CFLAGS} -fPIC -c -o $@ $<
bin/rrbridge-kiwi.so: ${BUILD_DIR}/rrbridge/module.kiwi.o ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@${CC} ${LIB_LDFLAGS} -o $@ $< -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
# OpenWebRX(+) uses the same native OpenSSL/wslay transport and bridge IPC.
extra_clean += ${BUILD_DIR}/rrbridge/module.openwebrx.o
${BUILD_DIR}/rrbridge/module.openwebrx.o: rrbridge/module.openwebrx.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@${CC} ${MEDIA_CFLAGS} -fPIC -c -o $@ $<
bin/rrbridge-openwebrx.so: ${BUILD_DIR}/rrbridge/module.openwebrx.o ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@${CC} ${LIB_LDFLAGS} -o $@ $< -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
endif
endif

.PHONY: test-rrbridge-kiwi
test-rrbridge-kiwi:
	@mkdir -p ${BUILD_DIR}/rrbridge
	@${CC} ${MEDIA_CFLAGS} -Wno-unknown-warning-option -Wall -Wextra $(RR_WARNING_FLAGS) -I. -o ${BUILD_DIR}/rrbridge/test.kiwi rrbridge/module.kiwi.c rrbridge/tests/kiwi.c -L. -Wl,-rpath,"${CURDIR}" -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
	@${BUILD_DIR}/rrbridge/test.kiwi

.PHONY: test-rrbridge-openwebrx
test-rrbridge-openwebrx:
	@mkdir -p ${BUILD_DIR}/rrbridge
	@${CC} ${MEDIA_CFLAGS} -Wno-unknown-warning-option -Wall -Wextra $(RR_WARNING_FLAGS) -I. -o ${BUILD_DIR}/rrbridge/test.openwebrx rrbridge/module.openwebrx.c rrbridge/tests/openwebrx.c -L. -Wl,-rpath,"${CURDIR}" -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
	@${BUILD_DIR}/rrbridge/test.openwebrx

# Bridge host uses the same named-section parser as rrserver (one source of truth).
ifneq ($(OS),DARWIN)
ifeq (${PLATFORM},posix)
rrbridge_host_objs := ${BUILD_DIR}/rrbridge/main.o
bins += bin/rrbridge
extra_clean += ${rrbridge_host_objs} bin/rrbridge
${BUILD_DIR}/rrbridge/main.o: rrbridge/main.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@${CC} ${MEDIA_CFLAGS} -c -o $@ $<
bin/rrbridge: ${rrbridge_host_objs} ${librustyaxe} ${librrprotocol} ${librrsdrutils}
	@mkdir -p bin
	@${CC} -o $@ ${rrbridge_host_objs} -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
endif
endif

.PHONY: check-rrbridge-native
check-rrbridge-native:
	@! grep -En 'mongoose\.h|\bmg_[[:alnum:]_]+\b|\bMG_EV_' rrbridge/main.c rrbridge/module.kiwi.c rrbridge/module.openwebrx.c || { echo 'Unexpected Mongoose dependency in rrbridge' >&2; exit 1; }

# Shared acquisition/DDC foundation, independent of either application's UI.
ifeq ($(USE_RTLSDR),true)
ifneq ($(OS),DARWIN)
ifeq ($(PLATFORM),posix)
rrsdr_objs := $(BUILD_DIR)/rrsdr/rtl.o $(BUILD_DIR)/rrsdr/slice.o
rrsdr_cflags := $(shell pkg-config --cflags librtlsdr)
rrsdr_libs := $(shell pkg-config --libs librtlsdr) -lliquid -lm -pthread
extra_clean += $(rrsdr_objs) bin/rrbridge-rtlsdr.so $(BUILD_DIR)/rrbridge/module.rtlsdr.o
bins += bin/rrbridge-rtlsdr.so
$(BUILD_DIR)/rrsdr/%.o: rrsdr/%.c rrsdr/rtl.h rrsdr/slice.h ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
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

