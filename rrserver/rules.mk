# Private helper for first-install account hashing (password via stdin, never argv).
extra_build += bin/rrhashpass
extra_clean += bin/rrhashpass bin/rr-password-hash
bin/rrhashpass: rrserver/password.hash.c rrserver/rules.mk mk/compile.mk
	@mkdir -p bin
	@$(CC) $(CFLAGS) -o $@ $< -lrrprotocol -lrustyaxe $(LDFLAGS)

CFLAGS_RRSERVER += -pthread
CFLAGS_RRSERVER += $(shell pkg-config --cflags openssl gio-2.0)
LDFLAGS_RRSERVER += $(shell pkg-config --libs openssl gio-2.0) -lwslay
LDFLAGS_RRSERVER += -pthread -lm $(SERVER_EXPORT_FLAGS) $(shell pkg-config --libs libcurl sqlite3)
# Headless servers may operate radios/SDRs and serve audio without host
# PulseAudio or ALSA device discovery (GStreamer/fwdsp remains separate).
# Default preserves existing audio inventory and card profile behavior.
# Optional Pulse/ALSA modules provide all host-audio discovery and profiles.
# Preserve the old build knob for compatibility; server itself has no
# libpulse or libasound SDK or link dependency in either configuration.
RRSERVER_HOST_AUDIO ?= yes
CFLAGS_RRSERVER += $(shell pkg-config --cflags libudev)
LDFLAGS_RRSERVER += $(shell pkg-config --libs libudev)
${BUILD_DIR}/rrserver/receiver.directory.o: CFLAGS_RRSERVER += $(shell pkg-config --cflags libcurl sqlite3)
${BUILD_DIR}/rrserver/receiver.openwebrx.o: CFLAGS_RRSERVER += $(shell pkg-config --cflags libcurl sqlite3)
${BUILD_DIR}/rrserver/receiver.spyserver.o: CFLAGS_RRSERVER += $(shell pkg-config --cflags libcurl sqlite3)
${BUILD_DIR}/rrserver/receiver.public.o: CFLAGS_RRSERVER += $(shell pkg-config --cflags libcurl sqlite3)
CFLAGS_RRSERVER += -DRRSERVER
rrserver := bin/rrserver
rrserver_objs += gpio.host.o
rrserver_objs += gpio.shared.o
rrserver_objs += cfg.files.o files.o objects.o serial.o gps.o hardware.o hardware.dummy.o cfg.radio.o backend.internal-parts.o cfg.gpio.o si5351.o hardware.si5351.o cfg.si5351.o
ifeq ($(USE_GPIO),true)
ifneq ($(OPTIONAL_SKIP_PREFLIGHT),true)
ifeq ($(shell $(PKG_CONFIG) --atleast-version=2.0 libgpiod && echo yes),)
$(error GPIO support requires libgpiod >= 2.0 development files; install libgpiod-dev or disable features.gpio)
endif
endif
# Keep the GPIO SDK flags on the actual server link, not just the GPIO
# compilation unit. With --as-needed the GPIO object must reference gpiod
# symbols so libgpiod remains an ELF DT_NEEDED dependency.
GPIO_CFLAGS := $(shell $(PKG_CONFIG) --cflags libgpiod)
GPIO_LIBS := $(shell $(PKG_CONFIG) --libs libgpiod)
${BUILD_DIR}/rrserver/gpio.o ${BUILD_DIR}/rrserver/gpio.shared.o: CFLAGS_RRSERVER += -DUSE_GPIO $(GPIO_CFLAGS)
LDFLAGS_RRSERVER += $(GPIO_LIBS)
endif
# Rebuild the adapter and relink when switching the feature without cleaning.
.PHONY: rrserver-gpio-config-check
${BUILD_DIR}/rrserver/gpio.config: rrserver-gpio-config-check
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(USE_GPIO)' > $@.tmp
	@cmp -s $@.tmp $@ || mv $@.tmp $@
	@rm -f $@.tmp
${BUILD_DIR}/rrserver/gpio.o ${BUILD_DIR}/rrserver/gpio.shared.o bin/rrserver: ${BUILD_DIR}/rrserver/gpio.config
extra_clean += ${BUILD_DIR}/rrserver/gpio.config
bins += ${rrserver}

rrserver_headers += $(wildcard rrserver/*.h)
rrserver_src = $(addprefix rrserver/,$(patsubst %.o,%.c,$(filter-out rrscript/host.o rrscript/sequence.bindings.o rrscript/audio.bindings.o graph.logic.o graph.control.o graph.codec.o graph.audio-model.o graph.audio-core.o graph.audio-engine.o graph.audio-pulse-profiles.o gpio.shared.o gpio.host.o,$(rrserver_objs))))

rrserver_objs += acl.o
# Compile the very same graph evaluator/codec sources for the server;
# the server never depends on GTK or the rrclient executable.
rrserver_objs += graph.codec.o
rrserver_objs += graph.audio-model.o # GTK-free shared PCM graph semantics
rrserver_objs += graph.audio-pulse-profiles.o # Shared host Pulse/PipeWire profile restore
rrserver_objs += graph.audio-core.o # Exact same topology/cycle validator as client
rrserver_objs += graph.audio-engine.o # Shared headless client/server PCM mixer and SRC
rrserver_objs += amp.o			# Support for amplifiers and their control
rrserver_objs += atu.o			# Support for auto-tuners and their control
#rrserver_objs += au.o			 # core abstractions
#rrserver_objs += au.pcm5102.o           # Support for TI PCM5102 i2c DAC
rrserver_objs += au.recording.o		# support for recording session audio
rrserver_objs += audit.o		# Store LOG_AUDIT Log() messages in the audit_log db table
rrserver_objs += backend.o		# Interface to various backends
rrserver_objs += backend.instance.o	# Allocated backend instance lifecycle
rrserver_objs += backend.internal.o	# Internal backend for real radios (rustyrig-fw)
rrserver_objs += backend.register.o	# Build-selected backend type registration
rrserver_objs += backend.worker.o       # Per-instance hardware workers and main-thread completions
rrserver_objs += backend.yaesu.o	# Native FT-891 Yaesu CAT (no Hamlib dependency)
rrserver_objs += bridge.access.o
rrserver_objs += bridge.hints.o
rrserver_objs += bridge.manager.o
rrserver_objs += cfg.acl.o
rrserver_objs += cfg.peer.o		# Peer configuration sections
rrserver_objs += cfg.rig.o		# Named rig configuration sections/views
rrserver_objs += cfg.rtp.o
rrserver_objs += channels.o		# Channel Memories
rrserver_objs += console.o		# Console support
rrserver_objs += database.o		# sqlite3 database stuff
rrserver_objs += database.accounting.o
rrserver_objs += database.privileges.o
rrserver_objs += database.rooms.o
rrserver_objs += database.users.o
rrserver_objs += defconfig.o		# Default configuration
rrserver_objs += events.o		# Our event hooks
rrserver_objs += events.admin.o
rrserver_objs += audio.routing.o   # Server-side RX graph routes
rrserver_objs += sdr.local.o      # Local RTL-SDR worker, persistent config and 16k slice PCM
rrserver_objs += hardware.watch.o # libudev USB/ALSA and PipeWire/Pulse device hotplug monitoring
rrserver_objs += events.quota.o
rrserver_objs += events.rig.o
rrserver_objs += events.rooms.o
rrserver_objs += events.users.o
rrserver_objs += faults.o		# Fault management/alerting
rrserver_objs += filters.o		# Support for managing BPF/LPF/HPF

###########################
# GUI on the radio itself #
###########################
#rrserver_objs += gui.o			# Support for a GUI on the OLED/Nextion (NYI)
#rrserver_objs += gui.fb.o		# Virtual framebuffer for GUI (NYI)
#rrserver_objs += gui.nextion.o		# Nextion display support (NYI)
###########################
rrserver_objs += gpio.o			# GPIO controls
rrserver_objs += hostlog.o		# Stream host Log() lines to FLAG_SYSLOG clients as binframes
rrserver_objs += help.o			# support for help menus from filesystem, if available
# User-agent bans are owned by librrprotocol (shared HTTP/native TLS policy).
rrserver_objs += i2c.o			# Support for i2c bus devices
rrserver_objs += identity.o
rrserver_objs += revocation.o
rrserver_objs += link.o		        # Authenticated server-link sessions
rrserver_objs += link.admin.o
rrserver_objs += link.mesh.o		# Shadow mesh adjacency and Dijkstra routing
rrserver_objs += link.native.o
rrserver_objs += link.tree.o		# Server-link tree admission and routing
rrserver_objs += mesh.auth.o
rrserver_objs += mesh.bootstrap.o
rrserver_objs += mesh.enroll.o	        # One-shot mesh enrollment client
rrserver_objs += mesh.enroll.native.o
rrserver_objs += mesh.native.client.o
rrserver_objs += mesh.native.listener.o
rrserver_objs += mesh.wss.o
rrserver_objs += mesh.wss.http.o
rrserver_objs += main.o			# main loop
rrserver_objs += media.o		# media channel provisioning
rrserver_objs += media.direct.o
rrserver_objs += network.o		# Network management/config for embedded hosts
rrserver_objs += performance.o	        # Five-minute process and cluster-state statistics
rrserver_objs += protection.o		# Protection features
rrserver_objs += platform.backlight.o
rrserver_objs += platform.controls.o
rrserver_objs += ptt.o			# Push To Talk controls (GPIO, CAT, etc)
rrserver_objs += receiver.directory.o
rrserver_objs += receiver.openwebrx.o
rrserver_objs += receiver.spyserver.o
rrserver_objs += receiver.public.o
rrserver_objs += directory.sources.edit.o # Same persisted provider config as standalone clients
rrserver_objs += relay.o
rrserver_objs += relay.catalog.o
rrserver_objs += relay.media.o
rrserver_objs += relay.sessions.o
rrserver_objs += relay.users.o
rrserver_objs += rig.compat.o		# Default-rig cat.state adapter
rrserver_objs += rig.properties.o	# Per-rig typed property state/control
rrserver_objs += rig.registry.o		# UUID-addressed runtime rig collection
rrserver_objs += rig.rooms.o		# Per-rig room and media bindings
rrserver_objs += rx.slice.o		# shared canonical RX slice identities
rrserver_objs += supervision.o
rrserver_objs += thermal.o		# Thermal management
rrserver_objs += timer.o		# Timers support
rrserver_objs += timer.clocktick.o	# Our 1hz timer
rrserver_objs += usage.o
rrserver_objs += unwind.o		# Support for stack unwinding on crashes
rrserver_objs += util.vna.o
rrserver_objs += waterfall.o		# support for sending a waterfall
rrserver_objs += webcam.o		# Support for v4l2 webcam on linux

# Application-owned handlers moved out of standalone librrprotocol.
rrserver_objs += srv.auth.o
rrserver_objs += srv.auth.passdb.o
rrserver_objs += srv.chat.error.o
rrserver_objs += srv.chat.o
rrserver_objs += srv.chat.whois.o
rrserver_objs += srv.client.o
rrserver_objs += srv.http.listeners.o
rrserver_objs += srv.http.o
rrserver_objs += srv.ptt.disconnect.o
rrserver_objs += srv.ping.o
rrserver_objs += srv.rigctl.o
rrserver_objs += srv.send.o
rrserver_objs += srv.session.o

# Protocol-facing application components, not shared library code.
rrserver_objs += http.api.o
rrserver_objs += http.bans.o
rrserver_objs += ws.mediachan.o

# A Hamlib-selected build links only the IPC proxy, never libhamlib.
ifeq ($(USE_HAMLIB),true)
rrserver_objs += backend.hamlib-proxy.o
rrserver_objs += hamlib.transport.o     # Per-rig socketpair and process supervision
endif

# RustyScript provides the shared control graph and scripting host.
# Clean targets cannot assume that the development SDK is installed.
ifneq ($(filter clean distclean uninstall gmatrix-clean,$(MAKECMDGOALS)),)
RRSERVER_SCRIPT_SDK_READY := yes
else
RRSERVER_SCRIPT_SDK_READY := $(shell pkg-config --exists librustyscript && echo yes)
endif
ifeq ($(RRSERVER_SCRIPT_SDK_READY),yes)
rrserver_objs += script.o
rrserver_objs += rrscript/host.o rrscript/sequence.bindings.o rrscript/audio.bindings.o
CFLAGS_RRSERVER += -DRR_HAVE_RUSTYSCRIPT $(shell pkg-config --cflags librustyscript 2>/dev/null)
RRSERVER_SCRIPT_LIBS := $(shell pkg-config --libs librustyscript 2>/dev/null)
# Check the actual linked runtime, not just the existence of librustyscript.pc.
# A stale .so can satisfy pkg-config but lack the required VM symbols.
.PHONY: rrserver-rustyscript-link-check
rrserver-rustyscript-link-check:
	@printf '%s\n' '#include <librustyscript/control.graph.h>' 'extern void *rrs_vm_new(void); int main(void) { rr_control_graph_t *g=rr_control_graph_new(); rr_control_graph_free(g); return !rrs_vm_new(); }' | \
	   $(CC) $(CFLAGS) $(shell pkg-config --cflags librustyscript) -x c - -x none $(RRSERVER_SCRIPT_LIBS) $(LDFLAGS) -o /dev/null || { \
	   echo 'ERROR: librustyscript runtime link failed; reinstall rebuilt librustyscript1 and librustyscript-dev'; \
	   echo 'pkg-config libs:'; pkg-config --libs librustyscript; exit 1; }
bin/rrserver: rrserver-rustyscript-link-check
${BUILD_DIR}/rrserver/rrscript/audio.bindings.o: rrscript/audio.bindings.c inc/rrscript/audio.h ${BUILD_HEADERS}
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRSERVER) $(CFLAGS) $(CFLAGS_WARN) -o $@ -c $< || exit 2
${BUILD_DIR}/rrserver/rrscript/sequence.bindings.o: rrscript/sequence.bindings.c inc/rrscript/sequence.h ${BUILD_HEADERS}
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRSERVER) $(CFLAGS) $(CFLAGS_WARN) -o $@ -c $< || exit 2
${BUILD_DIR}/rrserver/rrscript/host.o: rrscript/host.c inc/rrscript/host.h ${BUILD_HEADERS}
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRSERVER) $(CFLAGS) $(CFLAGS_WARN) $(shell pkg-config --cflags libcurl) -o $@ -c $< || exit 2
else
$(error Installed librustyscript development package required for shared control graph)
endif

# Build shared, GTK-free routing sources into rrserver with its own flags.
${BUILD_DIR}/rrserver/gpio.shared.o: rrgpio/line.c inc/rrgpio/line.h
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRSERVER) $(CFLAGS) $(CFLAGS_WARN) -o $@ -c $<

${BUILD_DIR}/rrserver/graph.audio-pulse-profiles.o: rrclient/audio.pulse-profiles.c inc/rrclient/audio.pulse-profiles.h inc/rrclient/audio.route.model.h
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRSERVER) $(CFLAGS) $(CFLAGS_WARN)  -o $@ -c $<

${BUILD_DIR}/rrserver/graph.audio-engine.o: rrclient/audio.engine.c inc/rrclient/audio.engine.h
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRSERVER) $(CFLAGS) $(CFLAGS_WARN) -o $@ -c $<

${BUILD_DIR}/rrserver/graph.audio-core.o: rrclient/audio.graph.c inc/rrclient/audio.graph.h
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRSERVER) $(CFLAGS) $(CFLAGS_WARN) -o $@ -c $<

${BUILD_DIR}/rrserver/graph.audio-model.o: rrclient/audio.route.model.c inc/rrclient/audio.route.model.h inc/rrclient/audio.graph.h
	@mkdir -p $(dir $@)
	@${CC} ${CFLAGS_RRSERVER} ${CFLAGS} ${CFLAGS_WARN} -o $@ -c $<

${BUILD_DIR}/rrserver/graph.codec.o: rrclient/control.graph.codec.c inc/rrclient/control.graph.h
	@mkdir -p $(dir $@)
	@${CC} ${CFLAGS_RRSERVER} ${CFLAGS} ${CFLAGS_WARN} -o $@ -c $<

rrserver_real_objs := $(foreach x, ${rrserver_objs}, ${BUILD_DIR}/rrserver/${x})
extra_clean += ${rrserver_real_objs}

${BUILD_DIR}/rrserver/%.o: rrserver/%.c ${rrserver_headers} ${BUILD_HEADERS} GNUmakefile rrserver/rules.mk ${BUILD_DIR}/build_config.h ${OBJECT_ORDER_ONLY}
	@${RM} -f $@
	@mkdir -p $(shell dirname $@)
	@echo "[compile] $< => $@"
	@${CC} ${CFLAGS_RRSERVER} ${CFLAGS} ${CFLAGS_WARN} ${extra_cflags} -o $@ -c $< || exit 1

bin/rrserver: ${EEPROM_REQUIRED} ${BUILD_HEADERS} ${libmongoose} ${rrserver_real_objs} ${MASTER_DB} ${libfwdspmgr} ${rrserver_src}
	@echo "[link] $@ from $(words ${rrserver_real_objs}) objects"
	@echo "[gpio] rrserver USE_GPIO=$(USE_GPIO) $(if $(filter true,$(USE_GPIO)),link=$(GPIO_LIBS),adapter=disabled)"
	@${CC}  -o $@ ${rrserver_real_objs} $(RRSERVER_SCRIPT_LIBS) -lrustyaxe -lrrprotocol -lfwdspmgr ${LDFLAGS} ${LDFLAGS_RRSERVER} $(if $(filter true,$(USE_MONGOOSE)),-lmongoose,) || exit 2
ifeq ($(USE_GPIO),true)
ifneq ($(OS),DARWIN)
	@readelf -d $@ | grep -Eq 'NEEDED.*libgpiod[.]so' || { echo "ERROR: GPIO enabled but $@ is not linked to libgpiod" >&2; exit 2; }
endif
endif
	@ls -a1ls $@
	@file $@
	@size $@

rrserver-deps:

###########
# Modules #
###########
# Receiver adapters use the existing loadable-module lifecycle and event bus.
ifneq ($(OS),DARWIN)
gps_modules := bin/rrserver-gps-nmea.so
# XXX: This is mongoose based but needs thats fixed asap
gps_modules += bin/rrserver-gpsd.so
bins += ${gps_modules}
bin/rrserver-gps-nmea.so: ${BUILD_DIR}/rrserver/module.gps-nmea.o
	@${CC} ${LIB_LDFLAGS} -o $@ $< -lrustyaxe -lrrprotocol ${LDFLAGS}
bin/rrserver-gpsd.so: ${BUILD_DIR}/rrserver/module.gpsd.o
	@${CC} ${LIB_LDFLAGS} -o $@ $< -lrustyaxe -lrrprotocol ${LDFLAGS}
extra_clean += ${BUILD_DIR}/rrserver/module.gps-nmea.o ${BUILD_DIR}/rrserver/module.gpsd.o ${gps_modules}

endif

# Hamlib compatibility module is opt-in at runtime; rrhamlib is a private executable.
# Never link libhamlib into rrserver.
ifeq (${USE_HAMLIB},true)
hamlib_module := bin/rrserver-hamlib.so
# A distinct CAT owner process; built alongside the optional legacy module.
bins += bin/rrhamlib
bin/rrhamlib: rrserver/rrhamlib.c rrserver/hamlib.ipc.h
	@mkdir -p bin
	@$(CC) $(CFLAGS) -pthread $(shell pkg-config --cflags hamlib) -o $@ rrserver/rrhamlib.c $(shell pkg-config --libs hamlib) $(LDFLAGS) -pthread
extra_clean += bin/rrhamlib
bins += ${hamlib_module}
${BUILD_DIR}/rrserver/backend.hamlib.o: CFLAGS_RRSERVER += $(shell pkg-config --cflags hamlib)
bin/rrserver-hamlib.so: ${BUILD_DIR}/rrserver/module.hamlib.o ${BUILD_DIR}/rrserver/backend.hamlib.o
	@${CC} ${LIB_LDFLAGS} -o $@ ${BUILD_DIR}/rrserver/module.hamlib.o ${BUILD_DIR}/rrserver/backend.hamlib.o -lrustyaxe -lrrprotocol $(shell pkg-config --libs hamlib) ${LDFLAGS}
endif
extra_clean += ${BUILD_DIR}/rrserver/backend.hamlib.o ${BUILD_DIR}/rrserver/module.hamlib.o bin/rrserver-hamlib.so

# Standalone preview/explicit hardware bring-up tool; no radio backend required.
ifneq ($(OS),DARWIN)
bins += bin/rr-dds-si5351
bin/rr-dds-si5351: ${BUILD_DIR}/rrserver/si5351-tool.o ${BUILD_DIR}/rrserver/si5351.o ${BUILD_DIR}/rrserver/hardware.si5351.o ${BUILD_DIR}/rrserver/hardware.o
	@${CC} -o $@ $(filter %.o,$^) -lrustyaxe ${LDFLAGS} || exit 1
extra_clean += ${BUILD_DIR}/rrserver/si5351-tool.o bin/rr-dds-si5351 bin/rr-si5351
endif

# Shared host-local GPIO provider registry (hardware SDK remains in the module).
${BUILD_DIR}/rrserver/gpio.host.o: rrgpio/host.c inc/rrgpio/host.h inc/rrgpio/provider.h
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	@${CC} ${CFLAGS_RRSERVER} ${CFLAGS} ${CFLAGS_WARN} -o $@ -c $<
