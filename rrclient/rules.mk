# The terminal renderer belongs to RustyUI, not RustyAxe.
RUSTYUI_PKG_CONFIG ?= pkg-config
ifeq ($(filter clean distclean uninstall gmatrix-clean,$(MAKECMDGOALS)),)
ifneq ($(shell $(RUSTYUI_PKG_CONFIG) --exists librustyui-curses && echo yes),yes)
$(error Installed librustyui-curses development headers/library required for rrclient)
endif
endif
CFLAGS_RRCLI += $(shell $(RUSTYUI_PKG_CONFIG) --cflags librustyui-curses 2>/dev/null)
# Soundboard GSubprocess/GInputStream live in libgio (core, not GTK).
CFLAGS_RRCLI += $(shell pkg-config --cflags gio-2.0)
LDFLAGS_RRCLI += $(shell pkg-config --libs gio-2.0)
RRCLIENT_UI_LIBS := $(shell $(RUSTYUI_PKG_CONFIG) --libs librustyui-curses librustyui 2>/dev/null)
# Fail before compiling if the installed backend metadata is broken.
ifeq ($(filter clean distclean uninstall gmatrix-clean,$(MAKECMDGOALS)),)
ifeq ($(filter -lrustyui-curses,$(RRCLIENT_UI_LIBS)),)
$(error Invalid librustyui-curses pkg-config linker flags; reinstall librustyui-curses-dev)
endif
endif
rrclient_headers += $(wildcard rrclient/*.h)
rrclient_src = $(patsubst %.o,%.c,$(filter-out rrscript/host.o rrscript/sequence.bindings.o rrscript/audio.bindings.o,$(rrclient_objs)))
gtk_headers := $(wildcard rrclient/gtk/*.h)

rrclient := bin/rrclient
rrclient_objs += ws.client.shared.o
rrclient_objs += files.o
rrclient_objs += objects.o
rrclient_objs += objects.events.o
bins += ${rrclient}
# This tool is only launched via pkexec on an explicit WWV Sync system time click.
bins += bin/rr-time-set-helper
bin/rr-time-set-helper: systime-helper/rr-time-set-helper.c
	@mkdir -p bin
	${CC} ${CFLAGS} -std=gnu11 -Wall -Wextra -o $@ $<

rrclient_objs += receiver.directory.o
rrclient_objs += receiver.connect.o
rrclient_objs += hotkeys.o
rrclient_objs += receiver.catalog.o
rrclient_objs += receiver.catalog.openwebrx.o
rrclient_objs += receiver.catalog.spyserver.o
rrclient_objs += receiver.catalog.public.o
rrclient_objs += directory.sources.edit.o # Editable prioritized SDR directory feeds
rrclient_objs += receiver.failover.o # Priority sequential/random connection candidate planner
rrclient_objs += receiver.favorite-groups.o # Local Favorites folders survive upstream refreshes
rrclient_objs += local.bridge.o
rrclient_objs += rig.group.o # Server-scoped visual rig labels and script-safe names
rrclient_objs += rrr.uri.o # Safe receive-only desktop protocol dispatcher
rrclient_objs += sdr.local.o # Client-owned RTL-SDR via rrsdr; no rrbridge/rrserver
rrclient_objs += local.modem.o # RX-only local worker for remote and local SDR PCM
rrclient_objs += spectrum.af.o
rrclient_curl_cflags := $(shell pkg-config --cflags libcurl sqlite3)
rrclient_curl_libs := $(shell pkg-config --libs libcurl sqlite3)
${BUILD_DIR}/rrclient/receiver.directory.o: extra_cflags += ${rrclient_curl_cflags}

rrclient_objs += audio.o audio.pulse-profiles.o soundboard.o vrig.audio.o vrig.mix.o
rrclient_objs += recordings.o # Local Ogg/FLAC recording and playback
rrclient_objs += recordings.codec.o # Native libFLAC and Ogg/Vorbis codec layer
# rrclient always includes native recording codecs (even without GTK).
# Do not silently strip missing libraries from the linker command. Show an
# actionable error before compiling, but allow dependency-free clean targets.
recording_codec_pkgs := flac vorbisenc vorbisfile vorbis ogg
ifeq ($(filter clean distclean uninstall gmatrix-clean,$(MAKECMDGOALS)),)
ifneq ($(shell pkg-config --exists $(recording_codec_pkgs) && echo yes),yes)
$(error rrclient requires native recording codec development packages: libflac-dev libogg-dev libvorbis-dev (Debian/Devuan). Install them or run ./install-deps.sh deb; missing pkg-config modules: $(shell for p in $(recording_codec_pkgs); do pkg-config --exists $p || printf '%s ' $p; done))
endif
endif
recording_codec_cflags := $(shell pkg-config --cflags $(recording_codec_pkgs) 2>/dev/null)
recording_codec_libs := $(shell pkg-config --libs $(recording_codec_pkgs) 2>/dev/null)
${BUILD_DIR}/rrclient/recordings.codec.o: extra_cflags += ${recording_codec_cflags}
rrclient_objs += audio.engine.o
rrclient_objs += audio.processors.o # Shared switch/gate/VAD DSP, no GTK dependency
rrclient_objs += audio.blocks.o # Core-owned persistent utility processor instances
rrclient_objs += audio.route.model.o # Shared client/server PCM graph parser and descriptors
rrclient_objs += audio.graph.o # GTK-free logical routing and bypass policies
rrclient_objs += control.graph.codec.o logic.model.o # Shared profile/import validation and topology
rrclient_objs += cat.o
rrclient_objs += cat.kpa500.o
rrclient_objs += cat.pty.o		# PTY CAT interface (./dev/ttyCAT0)
rrclient_objs += cat.yaesu.o
rrclient_objs += cfg.network.o          # network config for embedded hosts
rrclient_objs += chat.whois.o
rrclient_objs += cmd.o
rrclient_objs += cmd.admin.o		# Server control tasks
rrclient_objs += cmd.chat.o		# chat commands
rrclient_objs += cmd.completion.o
rrclient_objs += cmd.exec.o
rrclient_objs += cmd.help.o		# help texts
rrclient_objs += cmd.misc.o		# unsorted commands
rrclient_objs += cmd.tabs.o		# tab/window switching
rrclient_objs += database.o
rrclient_objs += channel.presets.o # Shared channel library JSON and receiver-independent RX apply
rrclient_objs += map.store.o # Separate local map/spot databases and Maidenhead positions
rrclient_objs += aprs.kiss.o # Shared binary KISS/AX25 decoder for local APRS map events
rrclient_objs += backup.o
rrclient_objs += config.layers.o
rrclient_objs += identity.store.o
rrclient_objs += connman.o		# connection manager
rrclient_objs += connecting.o	# connection progress snapshots
rrclient_objs += defconfig.o		# default config values
rrclient_objs += events.o		# event handlers
rrclient_objs += thread.dispatch.o
rrclient_objs += frontend.o		# Frontend module host interface
rrclient_objs += m_privmsg.o		# irc privmsg (NYI)
rrclient_objs += main.o			# main loop
rrclient_objs += media.direct.o
rrclient_objs += media.o		# media channel subscribe handling
rrclient_objs += rooms.o		# joined room tracking
rrclient_objs += rrclient.o		# client connection state & core connect/disconnect
rrclient_objs += sercom.o
rrclient_objs += serial.o 
rrclient_objs += supervision.o
rrclient_objs += ui.o			# User interface wrapper (TUI/GTK)
rrclient_objs += ui.bell.o		# Bell/sounds support for the UI
rrclient_objs += ui.statusbar.o
rrclient_objs += ui.serverpicker.o
rrclient_objs += ui.workspace.o
rrclient_objs += ui.layout.o
rrclient_objs += typing.o               # Ephemeral connection-scoped presence
rrclient_objs += userlist.o
rrclient_objs += vfo.o			# VFO management
rrclient_objs += webcam.o		# client-side v4l2 webcam video source
rrclient_objs += win32.o		# support to run in windows
rrclient_objs += wsjtx.o

# XXX: Need moved to librustyirc ASAP
rrclient_objs += cli.irc.o
rrclient_objs += dcc.o
rrclient_objs += irc.o
rrclient_objs += irc.audio.session.o
rrclient_objs += irc.compat.o
rrclient_objs += irc.dcc.o
rrclient_objs += irc.stats.o

#######
# GTK #
#######
# The GTK frontend is built as a dynamically loaded module (bin/rrgtk.so).
# Core rrclient never links GTK; the module carries the GTK dependency.
ifneq (${USE_GTK},false)
USE_GTK := ${USE_GTK}
gtk_module := bin/rrclient-gtk.so
bins += ${gtk_module}

gtk_module_objs += gtk/cfg.gtkcss.o	# GTK CSS from config file
gtk_module_objs += gtk/gtk.admin.o	# Admin tab
gtk_module_objs += gtk/gtk.admin.controls.o # Node and platform controls
gtk_module_objs += gtk/gtk.admin.access.o   # Access requests and grant review
gtk_module_objs += gtk/gtk.admin.security.o # Mesh trust and revocation
gtk_module_objs += gtk/gtk.admin.cells.o    # Administrative table renderers
gtk_module_objs += gtk/gtk.admin.password.o # Password dialog
gtk_module_objs += gtk/gtk.admin.sessions.o # Session actions
gtk_module_objs += gtk/gtk.admin.privgroup.o # Privilege set editing
gtk_module_objs += gtk/gtk.admin.selection.o # Administrative table selection and filtering
gtk_module_objs += gtk/gtk.alertdialog.o # alert/error/warning dialogs
gtk_module_objs += gtk/gtk.graph.o # Shared graph canvas for routing and pipeline editor
gtk_module_objs += gtk/gtk.audio-routing.o # RX ear routing window
gtk_module_objs += gtk/gtk.note.o
gtk_module_objs += gtk/gtk.soundboard.o # Colored soundboard pad panels
gtk_module_objs += gtk/gtk.control-graph.o # Boolean gate block view and wiring
gtk_module_objs += gtk/gtk.confirm.o # Reusable privileged-action GTK presentation
gtk_module_objs += gtk/gtk.server-routing.o # Remote revisioned server graph configuration editor
gtk_module_objs += gtk/gtk.modem-terminal.o # Keyboard-mode terminal, streaming TX and key-down timer
ifeq (${USE_GSTREAMER},true)
gtk_module_objs += gtk/gtk.pipeline-editor.o # Embedded GStreamer pipeline editor
gtk_module_objs += gtk/gtk.pipeline-model.o # Shared pipeline graph/model
endif
gtk_module_objs += gtk/gtk.control-panel.o # Draggable in-client control popups
gtk_module_objs += gtk/gtk.chat.o	# Chat related stuff
gtk_module_objs += gtk/gtk.chat-context.o
gtk_module_objs += gtk/gtk.chat-protocol.o
gtk_module_objs += gtk/gtk.chat.highlight.o
gtk_module_objs += gtk/gtk.chat.links.o
gtk_module_objs += gtk/gtk.codecpicker.o # codec picker widget
gtk_module_objs += gtk/gtk.connect-button.o
gtk_module_objs += gtk/gtk.connecting.o # Retro sign-on dialog
gtk_module_objs += gtk/gtk.clock.o # Amber VFD-style local/UTC floating clock
gtk_module_objs += gtk/gtk.profile.o # Optional GTK stall watchdog and callback timing
gtk_module_objs += gtk/gtk.core.o            # Support for a GTK user interface
gtk_module_objs += gtk/gtk.local-browser.o # Reusable local file manager with injectable toolbars
gtk_module_objs += gtk/gtk.scripts.o # Client RustyScript manager
gtk_module_objs += gtk/gtk.script-gui.o # GTK renderer for toolkit-neutral script controls
gtk_module_objs += gtk/gtk.files.o
gtk_module_objs += gtk/gtk.recordings.o # Client recording browser
gtk_module_objs += gtk/gtk.recording-player.o # Waveform player and transport controls
gtk_module_objs += gtk/gtk.file-editor.o # configuration tab
gtk_module_objs += gtk/gtk.floating-panel.o
gtk_module_objs += gtk/gtk.scale-container.o # Per-panel native widget zoom wrapper
gtk_module_objs += gtk/gtk.fm-mode.o	# FM mode dialog
gtk_module_objs += gtk/gtk.freqentry.o	# Frequency Entry Widget
gtk_module_objs += gtk/gtk.help.o
gtk_module_objs += gtk/gtk.hotkey.o # Hotkey support
gtk_module_objs += gtk/gtk.identity.o # Local identity and certificate manager
gtk_module_objs += gtk/gtk.irc-format.o # IRC color and Pango markup formatting
gtk_module_objs += gtk/gtk.output.o # Chat/status output and backlog
gtk_module_objs += gtk/gtk.kiwi-panel.o # KiwiSDR floating control panel
gtk_module_objs += gtk/gtk.icons.o
gtk_module_objs += gtk/gtk.logview.o
gtk_module_objs += gtk/gtk.mode-box.o	# Modulation Mode / width box
gtk_module_objs += gtk/gtk.privileges.o
gtk_module_objs += gtk/gtk.receiver-directory.o # Cached public receiver browser
gtk_module_objs += gtk/gtk.directory-sources.o # Editable SDR source list
gtk_module_objs += gtk/gtk.catalog.o # Catalog presentation and inventory state
gtk_module_objs += gtk/gtk.catalog.local.o # Local serial and WSJT-X inventory
gtk_module_objs += gtk/gtk.catalog.health.o # Cluster health and history
gtk_module_objs += gtk/gtk.catalog.view.o # Catalog tree presentation and filtering
gtk_module_objs += gtk/gtk.catalog.controls.o # Property and rig menu controls
gtk_module_objs += gtk/gtk.catalog.inventory.o # Inventory snapshots and domain union
gtk_module_objs += gtk/gtk.screensaver.o # Idle screensaver and gmatrix launcher
gtk_module_objs += gtk/gtk.serial.o
gtk_module_objs += gtk/gtk.spectrum.o
gtk_module_objs += gtk/gtk.supervision.o # Independent supervision dialogs
ifeq (${USE_LIBNOTIFY},true)
gtk_module_objs += gtk/gtk.notify.o	# Support for libnotify
notify_ldflags := $(shell pkg-config --libs libnotify)
endif
gtk_module_objs += gtk/gtk.ptt-btn.o	# Push To Talk (PTT) button in GUI
gtk_module_objs += gtk/gtk.serveredit.o	# Serve editor
gtk_module_objs += gtk/gtk.serverpick.o	# server picker window
gtk_module_objs += gtk/gtk.syslog.o	# syslog tab
gtk_module_objs += gtk/gtk.tabs.menu.o
gtk_module_objs += gtk/gtk.tabs.o
gtk_module_objs += gtk/gtk.decoders.o # independent RX decoder window
gtk_module_objs += gtk/gtk.channel-presets.o # Cross-receiver channel memory manager
gtk_module_objs += gtk/gtk.map.o # Offline dual-scale Natural Earth and decode spot map
gtk_module_objs += gtk/gtk.terminal.o
gtk_module_objs += gtk/gtk.txpower.o	# TX power box
gtk_module_objs += gtk/gtk.userlist.o	# GTK part of the userlist
gtk_module_objs += gtk/gtk.vfo-box.o	# VFO box element
gtk_module_objs += gtk/gtk.vol-box.o	# Volume widget
gtk_module_objs += gtk/gtk.winmgr.o	# window management
gtk_module_objs += gtk/gtk.window.o # Main window layout, fullscreen and dialogs
gtk_module_objs += gtk/gtk.webcam.o	# webcam/video viewer window
gtk_module_objs += gtk/gtk.zoom.o       # Whole-interface GTK zoom
gtk_module_objs += gtk/module.o	        # Module entry points
gtk_module_objs += gtk/ui.speech.o	# Support for screener readers
endif

###########################################


# Application-owned handlers moved out of standalone librrprotocol.
rrclient_objs += cli.alert.o
rrclient_objs += cli.chat.o
rrclient_objs += cli.error.o
rrclient_objs += cli.main.o
rrclient_objs += cli.media.o
rrclient_objs += cli.notice.o
rrclient_objs += cli.ping.o
rrclient_objs += cli.rigctl.o
rrclient_objs += cli.syslog.o

# Protocol-facing application components, not shared library code.
rrclient_objs += cfg.servers.o
rrclient_objs += ws.auth.o
rrclient_objs += ws.serial.o

# RustyScript provides the shared control graph and scripting host.
# A maintenance target must not need installed SDKs merely to remove
# generated objects. Retain the full object list for extra_clean, but
# enforce the SDK and link checks on actual builds.
ifneq ($(filter clean distclean uninstall gmatrix-clean,$(MAKECMDGOALS)),)
RRCLIENT_SCRIPT_SDK_READY := yes
else
RRCLIENT_SCRIPT_SDK_READY := $(shell pkg-config --exists librustyscript && echo yes)
endif
ifeq ($(RRCLIENT_SCRIPT_SDK_READY),yes)
rrclient_objs += script.o
rrclient_objs += rrscript/host.o rrscript/sequence.bindings.o rrscript/audio.bindings.o
CFLAGS_RRCLI += -DRR_HAVE_RUSTYSCRIPT $(shell pkg-config --cflags librustyscript 2>/dev/null)
RRCLIENT_SCRIPT_LIBS := $(shell pkg-config --libs librustyscript 2>/dev/null)
# Check the actual linked runtime, not just the existence of librustyscript.pc.
# A stale .so can satisfy pkg-config but lack the required VM symbols.
.PHONY: rrclient-rustyscript-link-check
rrclient-rustyscript-link-check:
	@printf '%s\n' '#include <librustyscript/control.graph.h>' 'extern void *rrs_vm_new(void); int main(void) { rr_control_graph_t *g=rr_control_graph_new(); rr_control_graph_free(g); return !rrs_vm_new(); }' | \
	   $(CC) $(CFLAGS) $(shell pkg-config --cflags librustyscript) -x c - -x none $(RRCLIENT_SCRIPT_LIBS) $(LDFLAGS) -o /dev/null || { \
	   echo 'ERROR: librustyscript runtime link failed; reinstall rebuilt librustyscript1 and librustyscript-dev'; \
	   echo 'pkg-config libs:'; pkg-config --libs librustyscript; exit 1; }
bin/rrclient: rrclient-rustyscript-link-check
${BUILD_DIR}/rrclient/rrscript/audio.bindings.o: rrscript/audio.bindings.c inc/rrscript/audio.h ${BUILD_HEADERS}
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRCLI) $(CFLAGS) $(CFLAGS_WARN) -o $@ -c $< || exit 2
${BUILD_DIR}/rrclient/rrscript/sequence.bindings.o: rrscript/sequence.bindings.c inc/rrscript/sequence.h ${BUILD_HEADERS}
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRCLI) $(CFLAGS) $(CFLAGS_WARN) -o $@ -c $< || exit 2
${BUILD_DIR}/rrclient/rrscript/host.o: rrscript/host.c inc/rrscript/host.h ${BUILD_HEADERS}
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS_RRCLI) $(CFLAGS) $(CFLAGS_WARN) $(shell pkg-config --cflags libcurl) -o $@ -c $< || exit 2
else
$(error Installed librustyscript development package required for shared control graph)
endif

rrclient_real_objs := $(foreach x, ${rrclient_objs}, ${BUILD_DIR}/rrclient/${x})
extra_clean += ${rrclient_real_objs}

gtk_module_real_objs := $(foreach x, ${gtk_module_objs}, ${BUILD_DIR}/rrclient/${x})
extra_clean += ${gtk_module_real_objs} ${gtk_module}

# GTK module objects need GTK cflags: compile with USE_GTK defined only for
# these files.
vte_gtk3_available := $(shell pkg-config --exists vte-2.91 && echo true)
ifeq ($(vte_gtk3_available),true)
VTE_CFLAGS := $(shell pkg-config --cflags vte-2.91) -DRR_HAVE_VTE=1
VTE_LIBS := $(shell pkg-config --libs vte-2.91)
endif
GTK_CFLAGS := ${GTK_MODULE_CFLAGS} ${VTE_CFLAGS}
# Embed the canonical .version at compile time, not a separately maintained UI string.
GTK_CFLAGS += -DRR_CLIENT_VERSION='"$(VERSION)"'
GTK_LDFLAGS := $(shell pkg-config --libs gtk+-3.0 sqlite3) ${VTE_LIBS} $(RRCLIENT_UI_LIBS) -lm
ifeq (${USE_GSTREAMER},true)
GTK_CFLAGS += $(shell pkg-config --cflags gstreamer-1.0 gstreamer-pbutils-1.0) -DRR_HAVE_GSTREAMER=1
GTK_LDFLAGS += $(shell pkg-config --libs gstreamer-1.0 gstreamer-pbutils-1.0)
endif

# Generate a catalog of literal log subsystems for the GTK level composer.
RR_LOG_SUBSYSTEM_SOURCES := $(shell find rrclient rrserver rrbridge fwdsp libfwdspmgr -type f \( -name '*.c' -o -name '*.h' \) 2>/dev/null)
RR_LOG_SUBSYSTEM_HEADER := ${BUILD_DIR}/rrclient/log-subsystems.h
${RR_LOG_SUBSYSTEM_HEADER}: tools/releng-log-subsystems.pl ${RR_LOG_SUBSYSTEM_SOURCES}
	@mkdir -p $(dir $@)
	@perl tools/releng-log-subsystems.pl > $@.tmp || { rm -f $@.tmp; exit 1; }
	@if test -r $@ && cmp -s $@.tmp $@; then touch $@; rm -f $@.tmp; else mv $@.tmp $@; fi

${BUILD_DIR}/rrclient/gtk/gtk.logview.o: ${RR_LOG_SUBSYSTEM_HEADER}
${BUILD_DIR}/rrclient/gtk/gtk.logview.o: extra_cflags += -I${BUILD_DIR}/rrclient

${BUILD_DIR}/rrclient/gtk/%.o: rrclient/gtk/%.c ${BUILD_HEADERS} GNUmakefile rrclient/rules.mk ${BUILD_DIR}/build_config.h $(wildcard rrclient/*.h) ${gtk_headers} ${OBJECT_ORDER_ONLY}
	@${RM} -f $@
	@mkdir -p $(shell dirname $@)
	@echo "[compile-gtk] $< => $@"
	@${CC} ${CFLAGS_RRCLI} ${CFLAGS} ${CFLAGS_WARN} ${extra_cflags} ${GTK_CFLAGS} -o $@ -c $< || exit 2

${BUILD_DIR}/rrclient/gtk/cfg.gtkcss.o: rrclient/gtk/cfg.gtkcss.c ${gtk_headers} ${BUILD_HEADERS} GNUmakefile rrclient/rules.mk ${BUILD_DIR}/build_config.h ${OBJECT_ORDER_ONLY}
	@${RM} -f $@
	@mkdir -p $(shell dirname $@)
	@echo "[compile-gtk] $< => $@"
	@${CC} ${CFLAGS_RRCLI} ${CFLAGS} ${CFLAGS_WARN} ${extra_cflags} ${GTK_CFLAGS} -o $@ -c $< || exit 2

${BUILD_DIR}/rrclient/gtk/module.o: rrclient/gtk/module.c ${gtk_headers} ${BUILD_HEADERS} GNUmakefile rrclient/rules.mk ${BUILD_DIR}/build_config.h ${OBJECT_ORDER_ONLY}
	@${RM} -f $@
	@mkdir -p $(shell dirname $@)
	@echo "[compile-gtk] $< => $@"
	@${CC} ${CFLAGS_RRCLI} ${CFLAGS} ${CFLAGS_WARN} ${extra_cflags} ${GTK_CFLAGS} -o $@ -c $< || exit 2

${BUILD_DIR}/rrclient/gtk/ui.speech.o: rrclient/gtk/ui.speech.c ${gtk_headers} ${BUILD_HEADERS} GNUmakefile rrclient/rules.mk ${BUILD_DIR}/build_config.h ${OBJECT_ORDER_ONLY}
	@${RM} -f $@
	@mkdir -p $(shell dirname $@)
	@echo "[compile-gtk] $< => $@"
	@${CC} ${CFLAGS_RRCLI} ${CFLAGS} ${CFLAGS_WARN} ${extra_cflags} ${GTK_CFLAGS} -o $@ -c $< || exit 2

# The pipeline editor and graph model belong to the GTK client.
${BUILD_DIR}/rrclient/gtk/gtk.pipeline-editor.o: rrclient/gtk/gtk.pipeline-editor.c rrclient/gtk/gtk.pipeline-editor.h rrclient/gtk/gtk.pipeline-model.h rrclient/gtk/gtk.graph.h ${BUILD_HEADERS} GNUmakefile rrclient/rules.mk ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@${CC} ${CFLAGS_RRCLI} ${CFLAGS} ${CFLAGS_WARN} ${GTK_CFLAGS} -o $@ -c $<

${BUILD_DIR}/rrclient/gtk/gtk.pipeline-model.o: rrclient/gtk/gtk.pipeline-model.c rrclient/gtk/gtk.pipeline-model.h ${BUILD_HEADERS} GNUmakefile rrclient/rules.mk ${OBJECT_ORDER_ONLY}
	@mkdir -p $(dir $@)
	@${CC} ${CFLAGS_RRCLI} ${CFLAGS} ${CFLAGS_WARN} ${GTK_CFLAGS} -o $@ -c $<

# The GTK frontend module. It resolves the frontend host API (and all core
# client API it uses) from the rrclient executable itself, which is linked
# with -rdynamic so the module's undefined symbols bind against the host at
# dlopen() time. Only GTK libraries are linked directly here.
${gtk_module}: ${BUILD_HEADERS} ${gtk_module_real_objs}
	@echo "[link] $@ from $(words ${gtk_module_real_objs}) objects"
	@${CC} ${LIB_LDFLAGS} -o $@ ${gtk_module_real_objs} ${GTK_LDFLAGS} ${notify_ldflags} || exit 2
	@ls -a1ls $@
	@file $@

${BUILD_DIR}/rrclient/aprs.kiss.o: modems/aprs/kiss.c modems/aprs/kiss.h ${BUILD_HEADERS} GNUmakefile rrclient/rules.mk ${BUILD_DIR}/build_config.h ${OBJECT_ORDER_ONLY}
	@mkdir -p $(shell dirname $@)
	@echo "[compile] $< => $@"
	@${CC} ${CFLAGS_RRCLI} ${CFLAGS} ${CFLAGS_WARN} ${extra_cflags} -o $@ -c $< || exit 2

${BUILD_DIR}/rrclient/%.o: rrclient/%.c ${BUILD_HEADERS} GNUmakefile rrclient/rules.mk ${BUILD_DIR}/build_config.h $(wildcard rrclient/*.h) ${OBJECT_ORDER_ONLY}
	@${RM} -f $@
	@mkdir -p $(shell dirname $@)
	@echo "[compile] $< => $@"
	@${CC} ${CFLAGS_RRCLI} ${CFLAGS} ${CFLAGS_WARN} ${extra_cflags} -o $@ -c $< || exit 2

${BUILD_DIR}/rrclient/%.o: ${BUILD_HEADERS} GNUmakefile rrclient/rules.mk ${BUILD_DIR}/build_config.h ${OBJECT_ORDER_ONLY}
	@${RM} -f $@
	@mkdir -p $(shell dirname $@)
	@echo "[compile] $< => $@"
	@${CC} ${CFLAGS_RRCLI} ${CFLAGS} ${CFLAGS_WARN} ${extra_cflags} -o $@ -c $< || exit 2

ifeq ($(OS),DARWIN)
RRCLIENT_AS_NEEDED_OFF :=
RRCLIENT_AS_NEEDED_ON :=
else
RRCLIENT_AS_NEEDED_OFF := -Wl,--no-as-needed
RRCLIENT_AS_NEEDED_ON := -Wl,--as-needed
endif

bin/rrclient: ${BUILD_HEADERS} ${libmongoose} ${rrclient_real_objs} ${libfwdspmgr}
	@echo "[link] $@ from $(words ${rrclient_real_objs}) objects"
	@${CC} $(CLIENT_EXPORT_FLAGS) -o $@ ${rrclient_real_objs} ${LDFLAGS_RRCLI} ${rrclient_curl_libs} ${recording_codec_libs} $(RRCLIENT_SCRIPT_LIBS) $(RRCLIENT_UI_LIBS) -lrustyaxe -lrrprotocol -lrustyirc -lcrypto -larchive $(RRCLIENT_AS_NEEDED_OFF) -lfwdspmgr $(RRCLIENT_AS_NEEDED_ON) -lm ${LDFLAGS} $(if $(filter true,$(USE_MONGOOSE)),-lmongoose,) || exit 2
	@ls -a1ls $@
	@file $@
	@size $@

# Shared hotkey registry smoke test: mock persistent settings, no GTK/TUI.
.PHONY: test-client-hotkeys
test-client-hotkeys:
	@mkdir -p $(BUILD_DIR)/rrclient
	@$(CC) $(CFLAGS) -Iinc -o $(BUILD_DIR)/rrclient/test-hotkeys rrclient/tests/hotkeys.c rrclient/hotkeys.c $(GLIB_LIBS) $(AXE_SYSTEM_LDFLAGS) -lrustyaxe
	@$(BUILD_DIR)/rrclient/test-hotkeys
