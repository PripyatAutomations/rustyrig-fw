//
// rrclient/defconfig.c: Here we store the hard-coded default configuration
//                    which is used for keys missing in the user's config
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <fwdsp/default-pipelines.h>
#include <rrclient/ui.statusbar.h>

const char *configs[] = {
#ifdef _WIN32
   "%APPDATA%\\rustyrigs\\rrclient.cfg", ".\\config\\rrclient.cfg"
#else
   "~/.config/rrclient.cfg", "/etc/rustyrig/rrclient.cfg"
#endif
};

const int num_configs = sizeof(configs) / sizeof(configs[0]);

/* Prefer fonts native to each desktop. All are optional: Pango falls back to the generic family, so no proprietary font is redistributed by RustyRig. Keep text
 * and measurement/readout typography distinct. */
#if defined(_WIN32)
#define RR_UI_FONT "\"Segoe UI\", \"Arial\", \"Sans\""
#define RR_MONO_FONT "\"Consolas\", \"DejaVu Sans Mono\", \"Monospace\""
#elif defined(__APPLE__)
#define RR_UI_FONT "\"Helvetica Neue\", \"Arial\", \"Sans\""
#define RR_MONO_FONT "\"Menlo\", \"DejaVu Sans Mono\", \"Monospace\""
#else
#define RR_UI_FONT "\"Cantarell\", \"Noto Sans\", \"DejaVu Sans\", \"Sans\""
#define RR_MONO_FONT "\"DejaVu Sans Mono\", \"Liberation Mono\", \"Monospace\""
#endif

/* Keep normal GTK theme defaults for generic labels and application chrome. */
#define DEFAULT_CSS                                                                                                                                            \
   "button, entry, combobox, spinbutton { font-family: inherit; font-size: inherit; }\n"                                                                       \
   "notebook tab label, headerbar label { font-family: " RR_UI_FONT "; font-weight: 600; }\n"                                                                  \
   "treeview, treeview.view { font-family: inherit; font-size: inherit; }\n"                                                                                   \
   "tooltip label { font-family: " RR_UI_FONT "; font-size: 10pt; }\n"                                                                                         \
   "@define-color rr_chat_highlight_nick yellow;\n"                                                                                                            \
   "#chat-view, #chat-view text { font-family: " RR_MONO_FONT "; font-size: 11pt; }\n"                                                                         \
   "#log-view, #host-log-view, #log-view text, #host-log-view text { font-family: " RR_MONO_FONT "; font-size: 10pt; }\n"                                      \
   "#freq-digit, #freq-digit-button { font-family: " RR_MONO_FONT "; font-size: 12pt; }\n"                                                                     \
   "#room-vfo-frequency { font-family: " RR_MONO_FONT "; font-size: 15pt; font-weight: bold; }\n"                                                              \
   "#room-vfo-row.room-vfo-active { background-color: #092b59; color: #f3faff; border: 1px solid #4d81b3; border-radius: 3px; }\n"                             \
   ".ptt-active { background: #b00000; color: white; font-weight: bold; }\n"                                                                                   \
   ".ptt-idle { background: #0a7a0a; color: white; font-weight: bold; }\n"                                                                                     \
   ".ptt-pending { background: #e6c200; color: black; font-weight: bold; }\n"                                                                                  \
   ".ptt-offline { background: #555555; color: white; font-weight: bold; }\n"                                                                                  \
   ".ptt-tot { background: #e07000; color: black; font-weight: bold; }\n"                                                                                      \
   ".conn-active { background: #0a7a0a; color: white; font-weight: bold; }\n"                                                                                  \
   ".conn-pending { background: #e6c200; color: black; font-weight: bold; }\n"                                                                                 \
   ".conn-idle { background: #b00000; color: white; font-weight: bold; }\n"                                                                                    \
   "#userlist-tree, #userlist-tree.userlist-icon { font-family: " RR_UI_FONT "; font-size: 10pt; }\n"                                                          \
   "label.rr-script-labeler { font-family: " RR_MONO_FONT                                                                                                      \
   "; font-size: 11pt; background-color: #f1eac8; color: #182129; padding: 4px 9px; border-radius: 2px; }\n"                                                   \
   "label.rr-script-voltmeter { font-family: " RR_MONO_FONT                                                                                                    \
   "; font-weight: bold; background-color: #101c27; color: #a3ebfb; border: 1px solid #557587; border-radius: 3px; padding: 7px 10px; }"

const char *default_css = DEFAULT_CSS;

defconfig_t defcfg[] = {
   {"db.vacuum.interval", "3h", "Automatic client.db VACUUM interval (d/h/m/s; bare minutes; 0 disables time trigger)", DEFCONFIG_STRING, NULL},
   {"db.vacuum.restarts", "3", "Client launches since last successful VACUUM (0 disables restart trigger)", DEFCONFIG_UINT, NULL},
   {"debug.db.show-sql", "false", "Developer diagnostic: log SQLite statements with all string literals masked as ********; bound parameters never shown (sensitive, default off)", DEFCONFIG_BOOL, NULL},
   {"debug.db.show-sql-unredacted", "false", "DANGER: when SQL logging is enabled, expose SQL literals including possible credentials; bound parameters remain unexpanded", DEFCONFIG_BOOL, NULL},
   {"security.scripting.path", "", "Script root; startup loads only *.rrs from its autoload/ subdirectory"},
   {"security.scripting.allow-unsafe-exec", "false", "Permit user scripts to spawn arbitrary binaries via exec or subproc (default off)", DEFCONFIG_BOOL, NULL},
   {"ui.status.collapse-buttons", "true", "GTK upper toolbar: true uses icon-only tool buttons; false shows labels when space allows", DEFCONFIG_BOOL, NULL},
   {"chat.send.burst", "4", "Client chat messages allowed in an immediate burst (1-100)", DEFCONFIG_UINT, NULL},
   {"chat.send.interval-ms", "2000", "Milliseconds between replenished outgoing chat tokens (100-60000)", DEFCONFIG_UINT, NULL},
   {"chat.send.queue-limit", "64", "Maximum locally queued outgoing chat messages (1-1000)", DEFCONFIG_UINT, NULL},
   {"receiver-directory.url", "https://cdn.aethersdr.com/kiwi.json", "Temporary HTTPS receiver directory mirror; empty disables fetching"},
   {"receiver-directory.openwebrx-url", "",
    "Optional OpenWebRX schema-1 HTTPS JSON catalog; empty keeps only the offline cache until an approved feed is configured"},
   {"receiver-directory.cache", "", "Local directory cache file; empty uses the user cache directory"},
   {"sdr.directory.recents", "10", "Maximum successful SDR connections shown under Recent SDRs (0-100, 0 disables list)", DEFCONFIG_UINT, NULL},
   {"dcc.bind", "0.0.0.0", "DCC CHAT/SEND TCP bind address"},
   {"dcc.host", "", "Advertised DCC CHAT/SEND IPv4 address; empty uses the IRC socket address"},
   {"dcc.port-min", "10000", "First DCC CHAT/SEND TCP listening port", DEFCONFIG_UINT, NULL},
   {"dcc.port-max", "10099", "Last DCC CHAT/SEND TCP listening port", DEFCONFIG_UINT, NULL},
   {"dcc.audio.bind", "0.0.0.0", "Client-to-client DCC audio UDP bind address"},
   {"dcc.audio.host", "", "Advertised DCC IPv4 address; empty uses IRC connection's local address"},
   {"dcc.audio.port-min", "10000", "First client DCC audio UDP port", DEFCONFIG_UINT, NULL},
   {"dcc.audio.port-max", "10099", "Last client DCC audio UDP port", DEFCONFIG_UINT, NULL},
   {"dcc.audio.encrypt", "false", "Encrypt DCC audio when compiled with RTP encryption", DEFCONFIG_BOOL, NULL},
   {"dcc.audio.mute", "false", "Mute microphone on client-to-client DCC audio sessions", DEFCONFIG_BOOL, NULL},
   {"voice.audio.mute", "false", "Mute microphone on rrprotocol peer voice calls", DEFCONFIG_BOOL, NULL},
   {"roomvoice.audio.mute", "false", "Locally mute room voice microphone even when room TALK is enabled", DEFCONFIG_BOOL, NULL},
   {"roomvoice.bandwidth-kbps", "512", "Advertised room voice link budget in kbit/s; codec selection remains automatic", DEFCONFIG_UINT, NULL},
   {"media.direct.prefer", "true", "Prefer authenticated direct RTP audio when available", DEFCONFIG_BOOL, NULL},
   {"server.cap.optional-meta", "true", "Negotiate optional object metadata extensions (false selects the v2 baseline)", DEFCONFIG_BOOL, NULL},
   {"server.login-timeout", "120", "Maximum seconds for each RustyRig login attempt including initial catalog synchronization; 0 uses 120", DEFCONFIG_UINT, NULL},
   {"server.reconnect-interval", "1", "Initial reconnect delay (1-59 seconds; legacy 60 resets to 1), doubles to 60; server profiles may override"},
   {"server.proxy", "", "Native SOCKS5 proxy URL; empty connects directly"},
   {"server.proxy.user", "", "Optional SOCKS5 authentication username"},
   {"server.proxy.pass", "", "Optional SOCKS5 authentication password"},
   FWDSP_VIDEO_PIPELINE_DEFAULTS FWDSP_AUDIO_PIPELINE_DEFAULTS(FWDSP_RIG_PCM_SOURCE){"audio.test-mode", "true", "Show and advertise tone/pink test codecs",
                                                                                     DEFCONFIG_BOOL, NULL},
   {"audio.mute-talkback", "true", "Mute RX stream during TX to suppress talkback", DEFCONFIG_BOOL, NULL},
   {"audio.pipeline-mode", "generated", "generated: selected PulseAudio devices (default); configured: explicit custom GStreamer pipelines"},
   {"audio.capture-devices", "", "Audio Device Setup: selected microphone/synthetic endpoints for the live patchbay"},
   {"audio.playback-devices", "", "Audio Device Setup: selected PulseAudio/PipeWire speaker endpoints for the live patchbay"},
   {"audio.capture-device", "none", "Audio Device Setup: primary capture endpoint; none disables microphone capture"},
   {"audio.playback-device", "default", "Audio Device Setup: primary playback endpoint for fwdsp/PulseAudio/PipeWire"},
   {"audio.capture-rate", "auto", "Audio Device Setup: capture rate; auto prefers 48000, codec PCM remains 16000"},
   {"audio.playback-rate", "auto", "Audio Device Setup: playback rate; auto prefers 48000, codec PCM remains 16000"},
   {"audio.volume.rx", "30", "Default RX volume", DEFCONFIG_UINT, NULL},
   {"audio.volume.tx", "40", "Default TX out vol", DEFCONFIG_UINT, NULL},
   {"codecs.allowed", FWDSP_DEFAULT_CODECS, "CODECs to support by default"},
   {"client.role", "", "Connection role: set to video-source for webcam feed connections"},
   {"callsign-lookup:cache-db", "$HOME/.local/state/rustyrig/rrclient-callsigns.db", "Client-local callsign lookup cache database"},
   {"callsign-lookup:use-cache", "true", "Cache local callsign lookup results"},
   {"callsign-lookup:path", "/usr/bin/callsign-lookup", "Callsign lookup helper executable"},
   {"webcam.device", "/dev/video0", "v4l2 device to grab frames from"},
   {"serial.ttyCAT0", NULL, "Reserved virtual rig CAT endpoint; configure bindings in routing"},
   {"serial.ttyHOST0", NULL, "Optional remote serial binding: host:<server endpoint>"},
   {"serial:ttyHOST0.baud", NULL, "Optional initial baud override; otherwise inherit server settings"},
   {"serial:ttyHOST0.mode", NULL, "Optional line-mode override; otherwise inherit server settings"},
   {"serial:ttyHOST0.buffer-bytes", "65536", "Bounded serial buffer; 0 keeps only one transfer block", DEFCONFIG_INT, NULL},
   {"serial:ttyCAT0.buffer-bytes", "8192", "Bounded local serial write buffer; 0 keeps one transfer block", DEFCONFIG_INT, NULL},
   {"serial:ttyCAT0.type", "pty", "Serial transport: pty, serial device or append-only capture file", DEFCONFIG_ENUM, "pty serial file"},
   {"serial:ttyCAT0.path", NULL, "PTY link or real serial device; defaults to cat.pty.path for ttyCAT0"},
   {"serial:ttyCAT0.mode", "8n1", "Serial data/parity/stop mode"},
   {"serial:ttyCAT0.vfo", "A", "CAT VFO for commands without an explicit selector"},
   {"serial:ttyCAT0.baud", "9600", "Serial baud rate (1200 through 115200 supported rates)", DEFCONFIG_INT, NULL},
   {"cat.pty.enable", "true", "Legacy CAT PTY option (floating ttyCAT is always available)", DEFCONFIG_BOOL, NULL},
   {"cat.pty.path", "$HOME/dev/ttyCAT", "Legacy floating ttyCAT PTY symlink path"},
   {"default.tx.power", "30", "Initial TX power slider percentage (0 inhibits PTT ON)", DEFCONFIG_FLOAT, NULL},
   {"log.audio", ":*3", "GStreamer debug level"},
   {"log.file", "rrclient.log", "Where to log"},
   {"log.http", "false", "Extra HTTP logging", DEFCONFIG_BOOL, NULL},
   {"log.http.crazy", "false", "HTTP wire logging", DEFCONFIG_BOOL, NULL},
   {"log.level", "info,event:debug", "What level of log events to keep"},
   {"log.show-ts", "true", "Show timestamps in log", DEFCONFIG_BOOL, NULL},
   {"net.tls.allowed-ciphers", "TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256",
    "Allowed TLS 1.3 cipher suites (colon-separated; TLS 1.3 only)"},
   {"net.http.hex-dump", "false", "Should we hexdump all http traffic?", DEFCONFIG_BOOL, NULL},
   {"networks.auto", NULL, "Which networks to autoconnect to"},
   {"path.help-dir", "/var/lib/rustyrig/help", "Path to find help-files"},
   {"fwdsp:subproc.max", "24", "Maximum client fwdsp processes", DEFCONFIG_UINT, NULL},
   {"fwdsp:hangtime", "5", "Seconds to keep unused client fwdsp alive", DEFCONFIG_UINT, NULL},
   {"fwdsp:pcm-hub", "true", "Route decoded client RX PCM to sink.client.dsp0", DEFCONFIG_BOOL, NULL},
   {"site:coordinates", NULL, "Station coordinates as latitude,longitude (optional)"},
   {"site:gridsquare", NULL, "Station Maidenhead grid square (optional)"},
   {"path.modules", "/usr/lib/rustyrig/modules/rrclient", "Where to find loadable modules"},
   {"path.audio-modules", "/usr/lib/rustyrig/modules/audio", "Shared optional Pulse/ALSA module directory"},
   {"ui.edit-delay", "3", "Seconds to suppress freq echoes after a local freq edit", DEFCONFIG_UINT, NULL},
   {"server.auto-connect", NULL, "Profile name to autoconnect on start"},
   {"server.sasl.user", "", "IRC SASL account; empty disables PLAIN authentication"},
   {"server.sasl.pass", "", "IRC SASL password (separate from server.pass)"},
   {"server.sasl.mechanism", "PLAIN", "IRC SASL mechanism: PLAIN or EXTERNAL"},
   {"irc.nick", "nonick", "Fallback IRC nickname when the server profile has no server.user"},
   {"tui.status-line", RRCLIENT_DEFAULT_STATUS_LINE, "Top row template with live ${variable} and IRC formatting escapes"},
   {"tui.room-status-line", RRCLIENT_DEFAULT_ROOM_STATUS_LINE, "Top row template for rooms without an attached VFO"},
   {"tui.status-chat", "false", "Allow unprefixed text from the status view to use the authoritative room", DEFCONFIG_BOOL, NULL},
   {"tui.use-color", "true", "Enable color in the TUI?", DEFCONFIG_BOOL, NULL},
   {"tui.use-mouse", "true", "Enable mouse in the TUI?", DEFCONFIG_BOOL, NULL},
   /* GTK is a loadable frontend; the host must retain its defaults even when rrclient itself is compiled without USE_GTK. */
   {"ui.full-screen", "true", "Go full-screen at start?", DEFCONFIG_BOOL, NULL},
   {"ui.screensaver", "matrix", "Optional fullscreen idle screensaver (matrix or none)", DEFCONFIG_ENUM, "matrix|none"},
   {"ui.screensaver.timeout", "3600", "Idle seconds before screensaver; 0 disables automatic launch", DEFCONFIG_UINT, NULL},
   {"ui.gtk.zoom", "100", "GTK interface zoom percent (25-300); Alt/Ctrl +/- change UI scale without resizing window", DEFCONFIG_UINT, NULL},
   {"ui.gtk.patchbay.block-style", "hybrid", "Patchbay block face finish; classic=flat, hybrid=beveled", DEFCONFIG_ENUM, "hybrid|classic"},
   {"ui.gtk.patchbay.block-decoration", "medium", "Patchbay highlight intensity without changing geometry", DEFCONFIG_ENUM, "none|subtle|medium|high"},
   {"profiling.core.stdout", "true", "Mirror core watchdog diagnostics to terminal in GUI mode only", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.watchdog", "true", "Keep lightweight GTK stall watchdog enabled", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.detailed", "false", "Enable verbose GTK profiling; Debug toolbar menu", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.stall-ms", "500", "UI heartbeat stall threshold in milliseconds (100-60000)", DEFCONFIG_UINT, NULL},
   {"profiling.gtk.slow-ms", "250", "Slow GTK callback threshold in milliseconds (10-60000)", DEFCONFIG_UINT, NULL},
   {"profiling.gtk.metrics", "true", "Include GTK METRIC records in detailed profiling", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.threads", "true", "Include Linux per-thread CPU and wait state on GTK stalls in detailed mode", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.heartbeat", "true", "Include periodic CPU and GTK heartbeat summaries in detailed mode", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.slow-callbacks", "true", "Report slow GTK callbacks while the profiler is running", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.events", "true", "Track active GTK event callbacks for independent stall attribution", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.spectrum", "true", "Emit AF/RF redraw and input-rate diagnostics during detailed GTK profiling", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.window-focus", "false", "Emit window-focus in/out metrics when detailed GTK profiling is enabled", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.stdout", "true", "Write GTK watchdog/profile diagnostics to stdout", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.file", "true", "Write GTK watchdog/profile diagnostics to home directory PID log", DEFCONFIG_BOOL, NULL},
   {"profiling.gtk.log", "true", "Mirror detailed GTK profile records to the client log subsystem", DEFCONFIG_BOOL, NULL},
   {"ui.gtk.widget-scale", "100", "GTK widget geometry and control size adjustment (50-200%); combined with desktop DPI and overall zoom", DEFCONFIG_UINT,
    NULL},
   {"ui.gtk.font-scale", "100", "GTK font size adjustment (50-200%); combined with desktop DPI and overall zoom", DEFCONFIG_UINT, NULL},
   {"ui.gtk.panel.snap-distance", "12", "Floating panel magnetic snap distance in logical pixels (0-256)", DEFCONFIG_UINT, NULL},
   {"ui.gtk.panel.snap-release", "26", "Floating panel snap release and undock resistance in logical pixels (0-256)", DEFCONFIG_UINT, NULL},
   {"ui.gtk.panel.dock-push-distance", "4", "Panel push beyond any workspace edge before docking, in logical pixels (0-256)", DEFCONFIG_UINT, NULL},
   {"ui.gtk.vfo-on-top", "false", "Place VFO controls at top of the rig window?", DEFCONFIG_BOOL, NULL},
   {"ui.gtk.main-tabstrip", "bottom", "Placement of main tabstrip: left,right,bottom,top", DEFCONFIG_ENUM, "left|right|bottom|top"},
   {"ui.gtk.vfo-docked", "true", "NYI: Docked or floating VFO?", DEFCONFIG_BOOL, NULL},
   {"ui.gtk.scrollback.chat", "800", "Max chat scrollback lines (0 = unlimited)", DEFCONFIG_UINT, NULL},
   {"ui.gtk.scrollback.syslog", "200", "Max syslog tab scrollback lines (0 = unlimited)", DEFCONFIG_UINT, NULL},
#ifdef _WIN32
   // windows hosts usually dont already have a gtk3 theme, so default to the included
   // windows 10 theme
   {"ui.gtk.theme", "Windows10", "Chosen light theme"},
   {"ui.gtk.theme.dark", "Windows10-Dark", "Chosen dark theme"},
#else  // _WIN32
   // On non-windows hosts, prefer the active theme in gtk3
   {"ui.gtk.theme", NULL, "Chosen light theme"},
   {"ui.gtk.theme.dark", NULL, "Chosen dark theme"},
#endif // _WIN32
   {"theme", "Stock", "Selected named theme (Stock uses built-in defaults)"},
   {"theme.patchbay.label.font", "Sans Bold 11", "PatchBay label tape font (Pango face, size, Bold/Italic; overridden per label)"},
   {"theme.patchbay.label.tape", "#f1eac8", "PatchBay label tape color (#RRGGBB)"},
   {"theme.patchbay.label.ink", "#182129", "PatchBay label ink color (#RRGGBB)"},
   {"theme.rackbay.label.font", "Sans Bold 11", "RackBay label tape font (Pango face, size, Bold/Italic; overridden per label)"},
   {"theme.rackbay.label.tape", "#d4d9dc", "RackBay label tape color (#RRGGBB)"},
   {"theme.rackbay.label.ink", "#19212a", "RackBay label ink color (#RRGGBB)"},
   {"theme.map.light.water", "", "Map light palette: Ocean / background (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.light.land", "", "Map light palette: Land (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.light.border", "", "Map light palette: Coastlines and borders (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.light.text", "", "Map light palette: Country and place labels (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.light.grid", "", "Map light palette: Grid lines (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.light.grid_text", "", "Map light palette: Maidenhead labels (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.light.aprs", "", "Map light palette: APRS markers (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.light.spot", "", "Map light palette: Decoded station markers (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.dark.water", "", "Map dark palette: Ocean / background (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.dark.land", "", "Map dark palette: Land (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.dark.border", "", "Map dark palette: Coastlines and borders (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.dark.text", "", "Map dark palette: Country and place labels (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.dark.grid", "", "Map dark palette: Grid lines (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.dark.grid_text", "", "Map dark palette: Maidenhead labels (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.dark.aprs", "", "Map dark palette: APRS markers (#RRGGBB; blank uses GTK theme)"},
   {"theme.map.dark.spot", "", "Map dark palette: Decoded station markers (#RRGGBB; blank uses GTK theme)"},
   {"theme.completion", "\00310", "mIRC color prefix for tab-completion candidates"},
   {"ui.win-digit-wait", "500", "Milliseconds to wait for a second Escape/Alt window number digit", DEFCONFIG_UINT, NULL},
   {"ui.ptt-ack-timeout", "2", "How long to wait for server to ACK ptt button?", DEFCONFIG_UINT, NULL},
   {"ui.ptt-hold-delay", "500", "Milliseconds before a PTT shortcut becomes hold-to-talk", DEFCONFIG_UINT, NULL},
   {"ui.bell.chat", "false", "Dings in chat for new messages?", DEFCONFIG_BOOL, NULL},
   {"ui.bell.chat-other", "", "Sound to play for normal chat messages"},
   {"ui.bell.chat-highlight", "", "Sound to play instead of a ding for msgs with our username in them"},
   {"ui.freqentry.scroll-divider", "1.0", "Scroll divider for VFO widgets, if needed", DEFCONFIG_FLOAT, NULL},
   {"ui.show-pings", "false", "Show Ping? Pong! notices", DEFCONFIG_BOOL, NULL},
   {"ui.auto-show-userlist", "true", "Restore the userlist when connected?", DEFCONFIG_BOOL, NULL},
   {"ui.userlist-width", "220", "Default width in pixels for GTK room user lists", DEFCONFIG_UINT, NULL},
   {"ui.userlist.irc.width", "0", "GTK irc roster width (0 fits all fields initially)", DEFCONFIG_UINT, NULL},
   {"ui.userlist.irc.height", "320", "GTK irc roster height", DEFCONFIG_UINT, NULL},
   {"ui.userlist.irc.dock-width", "0", "GTK irc roster dock-width (0 fits all fields initially)", DEFCONFIG_UINT, NULL},
   {"ui.userlist.irc.columns", "0,1,2,3,4", "GTK irc roster columns", DEFCONFIG_STRING, NULL},
   {"ui.userlist.vfo.width", "0", "GTK vfo roster width (0 fits all fields initially)", DEFCONFIG_UINT, NULL},
   {"ui.userlist.vfo.height", "320", "GTK vfo roster height", DEFCONFIG_UINT, NULL},
   {"ui.userlist.vfo.dock-width", "0", "GTK vfo roster dock-width (0 fits all fields initially)", DEFCONFIG_UINT, NULL},
   {"ui.userlist.vfo.columns", "0,1,2,3,4", "GTK vfo roster columns", DEFCONFIG_STRING, NULL},
   {"ui.userlist.room.width", "0", "GTK room roster width (0 fits all fields initially)", DEFCONFIG_UINT, NULL},
   {"ui.userlist.room.height", "320", "GTK room roster height", DEFCONFIG_UINT, NULL},
   {"ui.userlist.room.dock-width", "0", "GTK room roster dock-width (0 fits all fields initially)", DEFCONFIG_UINT, NULL},
   {"ui.userlist.room.columns", "0,1,2,3,4", "GTK room roster columns", DEFCONFIG_STRING, NULL},
   {"ui.save-on-exit", "false", "Save window placements and config on exit?", DEFCONFIG_BOOL, NULL},
   {"ui.shared-input-history", "true", "Share chat input history between rooms", DEFCONFIG_BOOL, NULL},
   {"ui.vfo.visocity", "1000", "Second to block CAT poll messages for input debouncing", DEFCONFIG_UINT, NULL},
   {NULL, NULL, NULL}};
