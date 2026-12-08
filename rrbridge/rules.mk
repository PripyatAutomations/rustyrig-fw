# KiwiSDR sound/control and waterfall use RustyAxe's native OpenSSL/wslay
# rr_transport client. No Mongoose transport exists in this bridge.
ifneq ($(OS),DARWIN)
ifeq (${PLATFORM},posix)
rrbridge_modules := bin/rrbridge-kiwi.so bin/rrbridge-openwebrx.so bin/rrbridge-rtl_tcp.so bin/rrbridge-spyserver.so bin/rrbridge-fmdx.so bin/rrbridge-novasdr.so bin/rrbridge-ubersdr.so
bins += ${rrbridge_modules}
extra_clean += ${BUILD_DIR}/rrbridge/module.kiwi.o ${rrbridge_modules}
${BUILD_DIR}/rrbridge/module.kiwi.o: rrbridge/module.kiwi.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -DRRBRIDGE_VERSION=\"$(VERSION)\" -fPIC -c -o $@ $<
bin/rrbridge-kiwi.so: ${BUILD_DIR}/rrbridge/module.kiwi.o ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@echo "[link] $@"
	$(Q)${CC} ${LIB_LDFLAGS} -o $@ $< -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
# OpenWebRX(+) uses the same native OpenSSL/wslay transport and bridge IPC.
extra_clean += ${BUILD_DIR}/rrbridge/module.openwebrx.o
${BUILD_DIR}/rrbridge/module.openwebrx.o: rrbridge/module.openwebrx.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -fPIC -c -o $@ $<
bin/rrbridge-openwebrx.so: ${BUILD_DIR}/rrbridge/module.openwebrx.o ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@echo "[link] $@"
	$(Q)${CC} ${LIB_LDFLAGS} -o $@ $< -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
# Network-only rtl_tcp exposes typed CU8 IQ; DSP stays in shared host graph.
extra_clean += ${BUILD_DIR}/rrbridge/module.rtl_tcp.o
${BUILD_DIR}/rrbridge/module.rtl_tcp.o: rrbridge/module.rtl_tcp.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -fPIC -c -o $@ $<
bin/rrbridge-rtl_tcp.so: ${BUILD_DIR}/rrbridge/module.rtl_tcp.o ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@echo "[link] $@"
	$(Q)${CC} ${LIB_LDFLAGS} -o $@ $< -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
# FM-DX MP3 WebSocket transport with optional read-only RF scan snapshots.
# ffmpeg stays optional at runtime; libcurl handles nonblocking Spectrum Graph reads.
extra_clean += ${BUILD_DIR}/rrbridge/module.fmdx.o
${BUILD_DIR}/rrbridge/module.fmdx.o: rrbridge/module.fmdx.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -fPIC -c -o $@ $<
bin/rrbridge-fmdx.so: ${BUILD_DIR}/rrbridge/module.fmdx.o ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@echo "[link] $@"
	$(Q)${CC} ${LIB_LDFLAGS} -o $@ $< -lrrprotocol -lrustyaxe -lcurl ${MEDIA_LDFLAGS}
# NovaSDR native Opus/ADPCM WebSocket receive bridge. Opus loads at runtime.
extra_clean += ${BUILD_DIR}/rrbridge/module.novasdr.o
${BUILD_DIR}/rrbridge/module.novasdr.o: rrbridge/module.novasdr.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -fPIC -c -o $@ $<
bin/rrbridge-novasdr.so: ${BUILD_DIR}/rrbridge/module.novasdr.o ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@echo "[link] $@"
	$(Q)${CC} ${LIB_LDFLAGS} -o $@ $< -lrrprotocol -lrustyaxe -lm -ldl ${MEDIA_LDFLAGS}
# UberSDR protocol v4 receive-only Opus bridge.
extra_clean += ${BUILD_DIR}/rrbridge/module.ubersdr.o
${BUILD_DIR}/rrbridge/module.ubersdr.o: rrbridge/module.ubersdr.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -fPIC -c -o $@ $<
bin/rrbridge-ubersdr.so: ${BUILD_DIR}/rrbridge/module.ubersdr.o ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@echo "[link] $@"
	$(Q)${CC} ${LIB_LDFLAGS} -o $@ $< -lrrprotocol -lrustyaxe -ldl -lcurl -lz ${MEDIA_LDFLAGS}
# Native SpyServer v2 complex IQ and on-demand RF waterfall.
extra_clean += ${BUILD_DIR}/rrbridge/module.spyserver.o
${BUILD_DIR}/rrbridge/module.spyserver.o: rrbridge/module.spyserver.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -fPIC -c -o $@ $<
bin/rrbridge-spyserver.so: ${BUILD_DIR}/rrbridge/module.spyserver.o ${librrprotocol} ${librustyaxe}
	@mkdir -p bin
	@echo "[link] $@"
	$(Q)${CC} ${LIB_LDFLAGS} -o $@ $< -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
endif
endif

.PHONY: test-rrbridge-startup
test-rrbridge-startup: bin/rrbridge bin/rrbridge-kiwi.so
	@bash rrbridge/tests/test_module_discovery.sh

.PHONY: test-rrbridge-kiwi
test-rrbridge-kiwi:
	@mkdir -p ${BUILD_DIR}/rrbridge
	@echo "[link] $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -Wno-unknown-warning-option -Wall -Wextra $(RR_WARNING_FLAGS) -I. -DRRBRIDGE_VERSION=\"$(VERSION)\" -o ${BUILD_DIR}/rrbridge/test.kiwi rrbridge/module.kiwi.c rrbridge/tests/kiwi.c -L. -Wl,-rpath,"${CURDIR}" -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
	@${BUILD_DIR}/rrbridge/test.kiwi

.PHONY: test-rrbridge-openwebrx
test-rrbridge-openwebrx:
	@mkdir -p ${BUILD_DIR}/rrbridge
	@echo "[link] $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -Wno-unknown-warning-option -Wall -Wextra $(RR_WARNING_FLAGS) -I. -o ${BUILD_DIR}/rrbridge/test.openwebrx rrbridge/module.openwebrx.c rrbridge/tests/openwebrx.c -L. -Wl,-rpath,"${CURDIR}" -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
	@${BUILD_DIR}/rrbridge/test.openwebrx

# Real-tone IQ decoding and speaker-mixer integration, no SDR hardware needed.
.PHONY: test-rrbridge-iq-audio
test-rrbridge-iq-audio: ${librrprotocol}
	@mkdir -p ${BUILD_DIR}/rrbridge
	@echo "[link] $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -Wall -Wextra -I. -o ${BUILD_DIR}/rrbridge/test.iq_audio rrbridge/tests/iq_audio.c -L. -Wl,-rpath,"${CURDIR}" -lrrprotocol -lm ${MEDIA_LDFLAGS}
	@${BUILD_DIR}/rrbridge/test.iq_audio
	@echo "[link] $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -Wall -Wextra -I. -o ${BUILD_DIR}/rrbridge/test.iq_speaker rrbridge/tests/iq_speaker.c -L. -Wl,-rpath,"${CURDIR}" -lrrprotocol -lm ${MEDIA_LDFLAGS}
	@${BUILD_DIR}/rrbridge/test.iq_speaker

# Bridge host uses the same named-section parser as rrserver (one source of truth).
ifneq ($(OS),DARWIN)
ifeq (${PLATFORM},posix)
rrbridge_host_objs := ${BUILD_DIR}/rrbridge/main.o
bins += bin/rrbridge
extra_clean += ${rrbridge_host_objs} bin/rrbridge
${BUILD_DIR}/rrbridge/main.o: rrbridge/main.c ${BUILD_HEADERS} ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	$(Q)${CC} ${MEDIA_CFLAGS} -c -o $@ $<
bin/rrbridge: ${rrbridge_host_objs} ${librustyaxe} ${librrprotocol} ${librrsdrutils}
	@mkdir -p bin
	@echo "[link] $@"
	$(Q)${CC} -o $@ ${rrbridge_host_objs} -lrrprotocol -lrustyaxe ${MEDIA_LDFLAGS}
endif
endif

.PHONY: check-rrbridge-native
check-rrbridge-native:
	@! grep -En 'mongoose\.h|\bmg_[[:alnum:]_]+\b|\bMG_EV_' rrbridge/main.c rrbridge/module.kiwi.c rrbridge/module.openwebrx.c rrbridge/module.rtl_tcp.c rrbridge/module.spyserver.c rrbridge/module.fmdx.c || { echo 'Unexpected Mongoose dependency in rrbridge' >&2; exit 1; }

