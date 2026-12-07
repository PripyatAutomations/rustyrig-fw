Name: rustyrig
Version: 1.0.8
Release: 1%{?dist}
Summary: RustyRig remote radio software
License: GPL-2.0-only
URL: https://github.com/PripyatAutomations/rustyrig-fw
Source0: %{name}-%{version}.tar.gz
BuildRequires: gcc, gcc-c++, git, make, pkgconfig, jq, python3
BuildRequires: pkgconfig(flac), pkgconfig(ogg), pkgconfig(vorbisenc), pkgconfig(vorbisfile), pkgconfig(vorbis)
BuildRequires: pkgconfig(librustyaxe), pkgconfig(librustyirc), pkgconfig(librrprotocol), pkgconfig(glib-2.0), pkgconfig(sqlite3), pkgconfig(libcurl)
BuildRequires: pkgconfig(gtk+-3.0), pkgconfig(gstreamer-1.0), pkgconfig(gstreamer-base-1.0)
BuildRequires: pkgconfig(libgpiod), pkgconfig(hamlib), ncurses-devel
BuildRequires: systemd-rpm-macros

%description
RustyRig software for remote operation of amateur radio stations.

%package libs
Summary: RustyRig shared libraries
%description libs
Runtime libraries used by RustyRig programs.

%package -n rustyrig-rrbridge
Summary: RustyRig SDR bridge and KiwiSDR module
%description -n rustyrig-rrbridge
Standalone SDR bridge executable and KiwiSDR driver for clients and servers.

%package -n rustyrig-modems
Summary: External software modem workers for RustyRig
%description -n rustyrig-modems
PSK, Olivia, FT8, WEFAX, APRS and multimon-ng modem subprocesses for RustyRig
server and client, installed outside the user executable PATH.

%package server
Summary: RustyRig radio server
Requires: %{name}-libs = %{version}-%{release}, jq, sqlite, systemd
Recommends: rustyrig-rrbridge, rustyrig-callsign-lookup, rustyrig-modems
%description server
Backend server for remote radio operation.

%package -n rustyrig-server-gpsd
Summary: GPSD receiver module for RustyRig server
Requires: %{name}-server = %{version}-%{release}
%description -n rustyrig-server-gpsd
Optional GPSD connection for station and rig coordinates.

%package client
Summary: RustyRig client
Requires: %{name}-libs = %{version}-%{release}, glib2, gstreamer1
Recommends: rustyrig-rrbridge, rustyrig-callsign-lookup
%description client
RustyRig client with TUI interface; the GTK interface ships separately
in rustyrig-client-gtk as a loadable module.
%package client-gtk
Summary: RustyRig GTK client module and GStreamer pipeline editor
Requires: %{name}-client = %{version}-%{release}, gtk3
%description client-gtk
GTK frontend for the RustyRig client, loaded from
/usr/lib/rustyrig/modules/rrclient by the core client's [modules] configuration,
and a standalone graph editor for GStreamer pipelines.

%package fwdsp
Summary: RustyRig GStreamer audio DSP service
Requires: %{name}-libs = %{version}-%{release}, gstreamer1, gstreamer1-plugins-base
%description fwdsp
GStreamer-based audio codec and pipeline service.

%prep
%autosetup

%build
%make_build PROFILE=radio WITH_MODEMS=yes

%install
install -Dpm0755 modems/ft8/rrmodem-ft8 %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-ft8
install -Dpm0755 modems/ft8/rrmodem-ft4 %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-ft4
install -Dpm0755 modems/rrmodem-wefax %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-wefax
install -Dpm0755 modems/rrmodem-aprs %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-aprs
install -Dpm0755 modems/rrmodem-multimon %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-multimon
install -Dpm0755 modems/rrmodem-rtty %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-rtty
install -Dpm0755 modems/rrmodem-hell %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-hell
install -Dpm0755 modems/rrmodem-mfsk %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-mfsk
install -Dpm0755 modems/rrmodem-navtex %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-navtex
install -Dpm0755 modems/rrmodem-thor %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-thor
install -Dpm0755 modems/rrmodem-cw %{buildroot}%{_prefix}/libexec/rustyrig/modems/rrmodem-cw
install -Dpm0755 bin/rrbridge %{buildroot}%{_bindir}/rrbridge
install -Dpm0755 bin/rrbridge-kiwi.so %{buildroot}/usr/lib/rustyrig/modules/rrbridge/rrbridge-kiwi.so
install -Dpm0755 bin/rrbridge-openwebrx.so %{buildroot}/usr/lib/rustyrig/modules/rrbridge/rrbridge-openwebrx.so
install -Dpm0755 bin/rrbridge-rtl_tcp.so %{buildroot}/usr/lib/rustyrig/modules/rrbridge/rrbridge-rtl_tcp.so
install -Dpm0755 bin/rrbridge-spyserver.so %{buildroot}/usr/lib/rustyrig/modules/rrbridge/rrbridge-spyserver.so
install -Dpm0755 bin/rrbridge-fmdx.so %{buildroot}/usr/lib/rustyrig/modules/rrbridge/rrbridge-fmdx.so
install -Dpm0755 bin/rrbridge-novasdr.so %{buildroot}/usr/lib/rustyrig/modules/rrbridge/rrbridge-novasdr.so
/usr/lib/rustyrig/modules/rrbridge/rrbridge-ubersdr.so
install -Dpm0755 bin/rrbridge-ubersdr.so %{buildroot}/usr/lib/rustyrig/modules/rrbridge/rrbridge-ubersdr.so
install -Dpm0755 bin/rrserver %{buildroot}%{_bindir}/rrserver
install -Dpm0755 bin/rrhashpass %{buildroot}/usr/lib/rustyrig/rrhashpass
for module in bin/rrserver-gps*.so; do install -Dpm0755 "$module" "%{buildroot}/usr/lib/rustyrig/modules/rrserver/${module##*/}"; done
install -Dpm0755 tools/rr-get-audit-log %{buildroot}%{_bindir}/rr-get-audit-log
install -Dpm0755 tools/rr-get-chat-log %{buildroot}%{_bindir}/rr-get-chat-log
install -Dpm0755 tools/rr-get-ptt-log %{buildroot}%{_bindir}/rr-get-ptt-log
install -Dpm0755 tools/rr-audio-preflight %{buildroot}%{_bindir}/rr-audio-preflight
install -Dpm0755 bin/rrclient %{buildroot}%{_bindir}/rrclient
install -Dpm0755 bin/rrclient-gtk.so %{buildroot}/usr/lib/rustyrig/modules/rrclient/rrclient-gtk.so
install -Dpm0755 bin/fwdsp %{buildroot}%{_bindir}/fwdsp
install -Dpm0755 libfwdspmgr.so %{buildroot}%{_libdir}/libfwdspmgr.so.0
install -Dpm0644 packaging/rrserver.service %{buildroot}%{_unitdir}/rustyrig-server.service
install -Dpm0755 packaging/rrserver.rc %{buildroot}%{_sysconfdir}/init.d/rrserver
install -Dpm0644 packaging/rustyrig.tmpfiles %{buildroot}%{_tmpfilesdir}/rustyrig.conf
install -Dpm0644 packaging/rustyrig-client.desktop %{buildroot}%{_datadir}/applications/rustyrig-client.desktop
install -Dpm0644 res/rustyrig.png %{buildroot}%{_datadir}/icons/hicolor/48x48/apps/rustyrig.png
for f in config/*.cfg config/*.md; do
  [ -f "$f" ] || continue
  [ "${f##*/}" != rrclient.callsign-lookup.cfg ] || continue
  [ "${f##*/}" != rrserver.callsign-lookup.cfg ] || continue
  install -Dpm0644 "$f" "%{buildroot}%{_sysconfdir}/rustyrig/${f##*/}"
done
install -Dpm0644 sql/sqlite.master.sql %{buildroot}%{_sharedstatedir}/rustyrig/sql/sqlite.master.sql
install -Dpm0644 sql/sqlite.master.preload.sql %{buildroot}%{_sharedstatedir}/rustyrig/sql/sqlite.master.preload.sql
install -Dpm0755 tools/dummy-rigctld.sh %{buildroot}%{_sharedstatedir}/rustyrig/tools/dummy-rigctld.sh
mkdir -p %{buildroot}%{_sharedstatedir}/rustyrig/{db,recordings,modems,www,help}
mkdir -p %{buildroot}%{_localstatedir}/log/rustyrig
chmod 0770 %{buildroot}%{_localstatedir}/log/rustyrig
if [ -d www ]; then find www -mindepth 1 -maxdepth 1 ! -name .git -exec cp -a {} %{buildroot}%{_sharedstatedir}/rustyrig/www/ \; ; fi
find help -mindepth 1 -maxdepth 1 ! -name .git -exec cp -a {} %{buildroot}%{_sharedstatedir}/rustyrig/help/ \;

%pre server
getent group rustyrig >/dev/null || groupadd -r rustyrig
getent passwd rustyrig >/dev/null || useradd -r -g rustyrig -d /var/lib/rustyrig -s /sbin/nologin rustyrig
getent group rustyrig-modems >/dev/null || groupadd -r rustyrig-modems
getent passwd rustyrig-modems >/dev/null || useradd -r -g rustyrig-modems -d /var/lib/rustyrig -s /sbin/nologin rustyrig-modems
%post libs -p /sbin/ldconfig
%postun libs -p /sbin/ldconfig
%systemd_post rustyrig-server.service
%preun server
%systemd_preun rustyrig-server.service
%postun server
%systemd_postun_with_restart rustyrig-server.service

%files -n rustyrig-modems
%{_prefix}/libexec/rustyrig/modems/rrmodem-multimon
%{_prefix}/libexec/rustyrig/modems/rrmodem-ft8
%{_prefix}/libexec/rustyrig/modems/rrmodem-ft4
%{_prefix}/libexec/rustyrig/modems/rrmodem-wefax
%{_prefix}/libexec/rustyrig/modems/rrmodem-aprs
%{_prefix}/libexec/rustyrig/modems/rrmodem-rtty
%{_prefix}/libexec/rustyrig/modems/rrmodem-hell
%{_prefix}/libexec/rustyrig/modems/rrmodem-mfsk
%{_prefix}/libexec/rustyrig/modems/rrmodem-navtex
%{_prefix}/libexec/rustyrig/modems/rrmodem-thor
%{_prefix}/libexec/rustyrig/modems/rrmodem-cw

%files -n rustyrig-rrbridge
%{_bindir}/rrbridge
/usr/lib/rustyrig/modules/rrbridge/rrbridge-kiwi.so
/usr/lib/rustyrig/modules/rrbridge/rrbridge-openwebrx.so
/usr/lib/rustyrig/modules/rrbridge/rrbridge-rtl_tcp.so
/usr/lib/rustyrig/modules/rrbridge/rrbridge-spyserver.so
/usr/lib/rustyrig/modules/rrbridge/rrbridge-fmdx.so
/usr/lib/rustyrig/modules/rrbridge/rrbridge-novasdr.so
%files libs
%{_libdir}/libfwdspmgr.so.0
%files server
%dir %attr(0770,rustyrig,rustyrig) %{_sharedstatedir}/rustyrig/db
%dir %attr(0770,rustyrig,rustyrig) %{_sharedstatedir}/rustyrig/recordings
%dir %attr(0770,rustyrig-modems,rustyrig-modems) %{_sharedstatedir}/rustyrig/modems
%{_bindir}/rrserver
%{_bindir}/rr-get-audit-log
%{_bindir}/rr-get-chat-log
%{_bindir}/rr-get-ptt-log
%{_bindir}/rr-audio-preflight
%{_unitdir}/rustyrig-server.service
%{_tmpfilesdir}/rustyrig.conf
%config(noreplace) %{_sysconfdir}/init.d/rrserver
%config(noreplace) %{_sysconfdir}/rustyrig/rrserver*.cfg
%config(noreplace) %{_sysconfdir}/rustyrig/ua-bans
%dir %attr(0770,rustyrig,rustyrig) %{_localstatedir}/log/rustyrig
%{_sharedstatedir}/rustyrig
/usr/lib/rustyrig/modules/rrserver/rrserver-gps-nmea.so
%files -n rustyrig-server-gpsd
/usr/lib/rustyrig/modules/rrserver/rrserver-gpsd.so
%files client
%dir %attr(0770,rustyrig,rustyrig) %{_sharedstatedir}/rustyrig/db
%dir %attr(0770,rustyrig,rustyrig) %{_sharedstatedir}/rustyrig/recordings
%{_bindir}/rrclient
%config(noreplace) %{_sysconfdir}/rustyrig/rrclient*.cfg
%dir /usr/lib/rustyrig/modules/rrclient
%files client-gtk
/usr/lib/rustyrig/modules/rrclient/rrclient-gtk.so
%{_datadir}/applications/rustyrig-client.desktop
%{_datadir}/icons/hicolor/48x48/apps/rustyrig.png
%files fwdsp
%{_bindir}/fwdsp
