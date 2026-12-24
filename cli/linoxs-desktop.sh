#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# linoxs desktop: a whole Linux desktop, Xfce, KDE Plasma or GNOME, in one
# window of the Mac. linoxs runs it as `linoxs desktop ...`.
#
#   linoxs desktop new NAME xfce|plasma|gnome [--size SIZE] [--no-mac-files]
#       an environment from debian:13 with that desktop (GNOME: with systemd,
#       which it needs); takes a few minutes and about 1.5 to 3 GB
#   linoxs desktop NAME [WIDTHxHEIGHT]
#       open it: the desktop runs inside one window, as you on the Mac
#   linoxs desktop add NAME xfce|plasma|gnome
#       the same in an environment that is there already (Debian or Ubuntu)
#
# Each desktop draws on the Mac's GPU if there is one for Linux programs
# (docs/gpu.md), else with the processor; -e LINOXS_OPENGL=cpu asks for that.
# It is nested in the window: a Linux desktop with its own panels and windows,
# not Mac windows.
set -eu
X="$(dirname "$0")/linoxs"
HOME_STORE="${LINOXS_HOME:-$HOME/.linoxs}"
# Its sessions do not bring the Mac apps up to date when they end: linoxs
# apps runs this, and that would run linoxs apps again, without end
export LINOXS_APPS_FOLLOW=0

usage() {
	echo "usage: linoxs desktop new NAME xfce|plasma|gnome [--size SIZE] [--no-mac-files]" >&2
	echo "       linoxs desktop add NAME xfce|plasma|gnome" >&2
	echo "       linoxs desktop [-e NAME[=VALUE]] [--env-file FILE] NAME [WIDTHxHEIGHT]" >&2
	exit 2
}
fail() { echo "linoxs: $*" >&2; exit 1; }

packages() {
	case "$1" in
	xfce) echo "xfce4 xfce4-terminal mousepad thunar labwc wl-clipboard mesa-vulkan-drivers libgl1-mesa-dri dbus dbus-x11 adwaita-icon-theme fonts-dejavu-core librsvg2-common" ;;
	plasma) echo "--no-install-recommends plasma-desktop plasma-workspace kwin-wayland konsole dolphin systemsettings breeze
		breeze-icon-theme kde-style-breeze qt6-wayland qml6-module-org-kde-kirigami plasma-workspace-wallpapers dbus
		dbus-user-session xwayland fonts-noto-core librsvg2-common libgl1-mesa-dri mesa-vulkan-drivers wl-clipboard" ;;
	gnome) echo "--no-install-recommends gnome-shell gnome-session gnome-terminal nautilus gnome-control-center
		gnome-text-editor dbus-user-session dbus-x11 xwayland adwaita-icon-theme fonts-cantarell librsvg2-common
		libgl1-mesa-dri mesa-vulkan-drivers gsettings-desktop-schemas systemd systemd-sysv libpam-systemd cage wl-clipboard xclip" ;;
	*) fail "$1: not a desktop linoxs knows; xfce, plasma or gnome" ;;
	esac
}

# What starts it, in the environment: one window of the Mac's compositor,
# inside which the desktop's own compositor runs.
session() {
	cat <<'EOF'
#!/bin/sh
# Made by linoxs desktop: the desktop, nested in one window of the Mac.
W=${W:-1280} H=${H:-800}
export LINOXS_WINDOW_SIZE="${W}x${H}"	# the window's first size, for the compositor in it
kind=${1:-$(cat /etc/linoxs-desktop)}
case $kind in xfce) t=Xfce ;; plasma) t="KDE Plasma" ;; gnome) t=GNOME ;; *) t=$kind ;; esac
export LINOXS_WINDOW_TITLE="${LINOXS_WINDOW_TITLE:-$t: $(hostname)}"	# the Mac window's title
export LANG="${LANG:-C.UTF-8}"	# GNOME's Terminal will not start without UTF-8
# The Mac's clipboard and the desktop's: the compositors nested here keep
# their own. It ends with the desktop, which is this process after exec
/usr/local/bin/linoxs-clipboard "$kind" "$WAYLAND_DISPLAY" $$ </dev/null >/dev/null 2>&1 &
# What linoxs desktop -e gave: also for what D-Bus and systemd start (GNOME's
# Terminal, KRunner), which are not the session's children
given() {
	[ -n "$LINOXS_DESKTOP_ENV" ] || return 0
	# shellcheck disable=SC2086
	dbus-update-activation-environment --systemd $LINOXS_DESKTOP_ENV 2>/dev/null ||
		dbus-update-activation-environment $LINOXS_DESKTOP_ENV 2>/dev/null || true
}
# On the Mac's GPU, if linoxs gui has one for us (else it turns Venus off) and
# Venus is installed: OpenGL through Zink, for the desktop and all in it, so
# browsers use the GPU too. Zink says 2.1 for want of transform feedback, which
# desktops and browsers do without (guest/init/gpu.c, firefox_env)
gpu=
if [ -e /dev/dri/renderD128 ] && [ -z "$VK_LOADER_DRIVERS_DISABLE" ] && [ "$LINOXS_OPENGL" != cpu ] &&
		ls /usr/share/vulkan/icd.d/virtio_icd*.json >/dev/null 2>&1; then
	gpu=1
	export LIBGL_ALWAYS_SOFTWARE=0 MESA_LOADER_DRIVER_OVERRIDE=zink
	export MESA_GL_VERSION_OVERRIDE="${MESA_GL_VERSION_OVERRIDE:-3.3}" MESA_GLES_VERSION_OVERRIDE="${MESA_GLES_VERSION_OVERRIDE:-3.0}"
fi
case $kind in
xfce)
	[ -n "$gpu" ] && export WLR_RENDERER=gles2 || export WLR_RENDERER=pixman
	export WLR_BACKENDS=wayland XDG_CURRENT_DESKTOP=XFCE
	given
	exec startxfce4 --wayland ;;
plasma)
	export XDG_CURRENT_DESKTOP=KDE KDE_FULL_SESSION=true KDE_SESSION_VERSION=6 XDG_MENU_PREFIX=plasma-
	if [ -n "$gpu" ]; then export KWIN_COMPOSE=O2; else export KWIN_COMPOSE=Q QT_QUICK_BACKEND=software; fi
	given
	exec kwin_wayland --wayland-display "$WAYLAND_DISPLAY" --socket wayland-kde --width "$W" --height "$H" \
		--xwayland --exit-with-session /usr/local/bin/linoxs-plasma-inner ;;
gnome)
	# GNOME's nested mode draws in an X11 window. Here that is a window of
	# cage, a compositor that shows one program filling its own window, with
	# an X server of its own (through linoxs's own X, GNOME fails to start
	# half the time, and in a plain X window of its own it crashes X)
	unset DISPLAY
	[ -n "$gpu" ] && export WLR_RENDERER=gles2 || export WLR_RENDERER=pixman
	export WLR_BACKENDS=wayland
	# Its nested mode keeps the size it starts with; linoxs-gnome-session
	# chooses another of these modes when the window changes (every 40
	# pixels, up to 5120x2880). Only gnome-shell has them: linoxs reads the
	# size it asks for from cage's variables, and 70 KB of them would hide it
	modes="${W}x${H}$(awk 'BEGIN { for (w = 640; w <= 5120; w += 40) for (h = 400; h <= 2880; h += 40) printf ":%dx%d", w, h }')"
	echo "$modes" >"${XDG_RUNTIME_DIR:-/tmp}/linoxs-gnome-modes"
	export XDG_CURRENT_DESKTOP=GNOME
	# a session bus of its own: what it starts (Terminal) then finds GNOME,
	# not the Mac's windows. Beside it, what its session manager would do:
	# Log Out, and following the window's size
	exec cage -- dbus-run-session -- sh -c '[ -z "$LINOXS_DESKTOP_ENV" ] || dbus-update-activation-environment $LINOXS_DESKTOP_ENV 2>/dev/null
		/usr/local/bin/linoxs-gnome-session &
		MUTTER_DEBUG_DUMMY_MODE_SPECS=$(cat "${XDG_RUNTIME_DIR:-/tmp}/linoxs-gnome-modes") exec gnome-shell --nested --wayland' ;;
esac
echo "linoxs desktop: no desktop here" >&2
exit 1
EOF
}

# GNOME without its session manager (decision 0019): Log Out, Power Off, and
# its screen following the window's size
gnome_session() {
	cat <<'EOF'
#!/usr/bin/gjs -m
// Made by linoxs desktop: what GNOME's session manager does for a nested
// GNOME, which runs without one. Started beside gnome-shell, whose parent
// it shares: gnome-shell is our parent (sh exec'ed it after starting us).
//  - Log Out and Power Off: the session ends, and with it the Mac window.
//  - The window's size: GNOME's nested mode keeps its first size; when cage's
//    window (the Mac's) changes, the largest of GNOME's modes that fits is
//    chosen (the session script gives it a grid of them).
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

const shell = new GLib.MainLoop(null, false);
const bus = Gio.DBus.session;
const read = path => new TextDecoder().decode(GLib.file_get_contents(path)[1]);
const stat = read('/proc/self/stat');
const parent = Number(stat.slice(stat.lastIndexOf(')') + 2).split(' ')[1]);

// The session ends with gnome-shell: then cage, and the Mac window
function end() {
    let pid = parent;
    try {
        if (read(`/proc/${pid}/comm`).trim() !== 'gnome-shell')
            pid = 0;
    } catch (e) {
        pid = 0;
    }
    // It takes its time to end (20 s and more): 3 s, then at once
    const which = pid ? `${pid}` : `$(pgrep -x -U "$(id -u)" gnome-shell)`;
    try {
        GLib.spawn_command_line_async(`sh -c 'kill -TERM ${which}; sleep 3; kill -KILL ${which} 2>/dev/null'`);
    } catch (e) {
    }
    shell.quit();
}

// ---- the session manager ----
const XML = `<node><interface name="org.gnome.SessionManager">
  <method name="Logout"><arg type="u" direction="in"/></method>
  <method name="Shutdown"/>
  <method name="Reboot"/>
  <method name="CanShutdown"><arg type="b" direction="out"/></method>
  <method name="CanRebootToFirmwareSetup"><arg type="b" direction="out"/></method>
  <method name="IsInhibited"><arg type="u" direction="in"/><arg type="b" direction="out"/></method>
  <method name="Inhibit"><arg type="s" direction="in"/><arg type="u" direction="in"/><arg type="s" direction="in"/><arg type="u" direction="in"/><arg type="u" direction="out"/></method>
  <method name="Uninhibit"><arg type="u" direction="in"/></method>
  <method name="GetInhibitors"><arg type="ao" direction="out"/></method>
  <method name="IsSessionRunning"><arg type="b" direction="out"/></method>
  <method name="Setenv"><arg type="s" direction="in"/><arg type="s" direction="in"/></method>
  <method name="RegisterClient"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="o" direction="out"/></method>
  <property name="SessionIsActive" type="b" access="read"/>
  <property name="InhibitedActions" type="u" access="read"/>
  <property name="Renderer" type="s" access="read"/>
  <signal name="InhibitorAdded"><arg type="o"/></signal>
  <signal name="InhibitorRemoved"><arg type="o"/></signal>
</interface></node>`;

let cookie = 0;
const manager = {
    // At once: GNOME's own dialog for it (EndSessionDialog) is drawn but
    // never finishes opening in nested GNOME, so it could not be confirmed
    Logout() { end(); },
    Shutdown() { end(); },
    Reboot() { end(); },
    CanShutdown() { return true; },
    CanRebootToFirmwareSetup() { return false; },
    IsInhibited() { return false; },
    Inhibit() { return ++cookie; },
    Uninhibit() {},
    GetInhibitors() { return []; },
    IsSessionRunning() { return true; },
    Setenv() {},
    RegisterClient() { return '/org/gnome/SessionManager/Client1'; },
    get SessionIsActive() { return true; },
    get InhibitedActions() { return 0; },
    get Renderer() { return ''; },
};
const exported = Gio.DBusExportedObject.wrapJSObject(XML, manager);
exported.export(bus, '/org/gnome/SessionManager');
Gio.bus_own_name_on_connection(bus, 'org.gnome.SessionManager', Gio.BusNameOwnerFlags.NONE, null, null);

// ---- the window's size ----
let want = '';
function follow(w, h) {
    const config = 'org.gnome.Mutter.DisplayConfig';
    bus.call(config, '/org/gnome/Mutter/DisplayConfig', config, 'GetCurrentState', null, null, 0, -1, null, (b, r) => {
        let state;
        try {
            state = b.call_finish(r).deepUnpack();
        } catch (e) {
            want = '';	// GNOME is not up yet: again next time
            return;
        }
        const [serial, monitors, logical] = state;
        if (!monitors.length)
            return;
        const [spec, modes] = monitors[0];
        let best = null, current = null;
        for (const [id, mw, mh, , , scales, props] of modes) {
            if (props['is-current']?.deepUnpack())
                current = id;
            if (mw <= w && mh <= h && (!best || mw * mh > best[1] * best[2]))
                best = [id, mw, mh, scales];
        }
        if (!best || best[0] === current)
            return;
        let scale = logical.length ? logical[0][2] : 1.0;
        if (!best[3].some(s => Math.abs(s - scale) < 0.001))
            scale = 1.0;
        b.call(config, '/org/gnome/Mutter/DisplayConfig', config, 'ApplyMonitorsConfig',
            new GLib.Variant('(uua(iiduba(ssa{sv}))a{sv})',
                [serial, 1, [[0, 0, scale, 0, true, [[spec[0], best[0], {}]]]], {}]),
            null, 0, -1, null, (b2, r2) => {
                try {
                    b2.call_finish(r2);
                } catch (e) {
                    want = '';
                }
            });
    });
}

// cage's X server (DISPLAY, which cage gives us): its screen is cage's
// window, which is the Mac's
let display = null;
GLib.setenv('GDK_BACKEND', 'x11', true);
try {
    const Gtk = (await import('gi://Gtk?version=4.0')).default;
    const Gdk = (await import('gi://Gdk?version=4.0')).default;
    Gtk.init();
    display = Gdk.Display.get_default();
} catch (e) {
    printerr(`linoxs-gnome-session: the window's size is not followed: ${e.message}`);
}
if (display) {
    GLib.timeout_add(GLib.PRIORITY_DEFAULT, 500, () => {
        const m = display.get_monitors().get_item(0);
        if (m) {
            const g = m.get_geometry(), s = m.get_scale_factor();
            const size = `${g.width * s}x${g.height * s}`;
            if (size !== want) {
                want = size;
                follow(g.width * s, g.height * s);
            }
        }
        return GLib.SOURCE_CONTINUE;
    });
}
shell.run();
EOF
}

# Text copied on one side is put on the other: our compositor (the Mac's
# clipboard) and the desktop's own, both through wlr-data-control, which
# wl-paste and wl-copy use. What was last copied either way is not copied
# back. GNOME's has none: its X server's selection, which it shares.
clipboard() {
	cat <<'EOF'
#!/bin/sh
# Made by linoxs desktop: the clipboard between the Mac and the desktop.
#   linoxs-clipboard KIND OUTER [PID]    the bridge, from the session script;
#                                        it ends when PID (the desktop) does
#   linoxs-clipboard --to KIND WHERE     (wl-paste --watch) stdin to the other side
run=${XDG_RUNTIME_DIR:?}
last=$run/linoxs-clipboard.last
if [ "$1" = --to ]; then
	t=$(mktemp) || exit 1
	cat >"$t"
	if [ -s "$t" ] && ! cmp -s "$t" "$last"; then	# not what was last copied, either way
		cp "$t" "$last"
		case $3 in
		:*) DISPLAY=$3 xclip -selection clipboard -i <"$t" ;;
		*) WAYLAND_DISPLAY=$3 wl-copy <"$t" ;;
		esac
	fi
	rm -f "$t"
	exit 0
fi
kind=$1 outer=$2 owner=${3:-}
: >"$last"
if [ -n "$owner" ]; then	# its watchers are clients of the Mac's window: they
	# would keep it open after the desktop has ended (logged out)
	( while kill -0 "$owner" 2>/dev/null; do sleep 1; done; pkill -P $$; kill $$ ) &
fi
before=$(ls "$run" /tmp/.X11-unix 2>/dev/null)
inner=
for i in $(seq 1 120); do	# the desktop's own, once it is there
	sleep 1
	case $kind in
	plasma) [ -S "$run/wayland-kde" ] && inner=wayland-kde ;;
	xfce) for f in "$run"/wayland-[0-9]*; do
		n=${f##*/}
		[ -S "$f" ] && [ "$f" != "$outer" ] && [ "$f" != "$run/$outer" ] && ! printf '%s\n' "$before" | grep -qx "$n" && inner=$n
	      done ;;
	gnome) # GNOME's own X server comes after cage's: once GNOME is up
	       pgrep -x gnome-shell >/dev/null || continue
	       sleep 3
	       for f in /tmp/.X11-unix/X*; do
		[ -S "$f" ] && ! printf '%s\n' "$before" | grep -qx "${f##*/}" && inner=:${f##*/X}
	       done ;;
	esac
	[ -n "$inner" ] && break
done
[ -n "$inner" ] || exit 0
if [ "$kind" = gnome ]; then	# GNOME's X server lets in who has its key
	XAUTHORITY=$(ls -t "/run/user/$(id -u)"/.mutter-Xwaylandauth.* "$run"/.mutter-Xwaylandauth.* 2>/dev/null | head -1)
	export XAUTHORITY
fi
WAYLAND_DISPLAY=$outer wl-paste -n -t text --watch "$0" --to "$kind" "$inner" &
if [ "$kind" = gnome ]; then
	# GNOME's own has no wlr-data-control: its X server's, which it shares,
	# looked at each second
	while sleep 1; do
		DISPLAY=$inner xclip -selection clipboard -o 2>/dev/null | "$0" --to "$kind" "$outer"
	done
else
	WAYLAND_DISPLAY=$inner wl-paste -n -t text --watch "$0" --to "$kind" "$outer"
fi
EOF
}

plasma_inner() {
	cat <<'EOF'
#!/bin/sh
# Made by linoxs desktop: Plasma's own part, inside KWin
dbus-update-activation-environment WAYLAND_DISPLAY DISPLAY XDG_CURRENT_DESKTOP KDE_FULL_SESSION \
	KDE_SESSION_VERSION XDG_MENU_PREFIX QT_QPA_PLATFORM QT_QUICK_BACKEND LIBGL_ALWAYS_SOFTWARE \
	MESA_LOADER_DRIVER_OVERRIDE MESA_GL_VERSION_OVERRIDE MESA_GLES_VERSION_OVERRIDE 2>/dev/null
kbuildsycoca6 >/dev/null 2>&1
/usr/lib/*/libexec/kactivitymanagerd >/dev/null 2>&1 &
kded6 >/dev/null 2>&1 &
# Logging out: Plasma's dialog asks org.kde.Shutdown (plasma-shutdown), which
# waits for Plasma's session manager, which this session has not (it needs
# logind). The request on the bus is enough: Plasma (this process after exec)
# ends, and with it KWin and the Mac window
me=$$
dbus-monitor --session "type='method_call',interface='org.kde.Shutdown'" 2>/dev/null |
	while read -r line; do
		case $line in *member=logout*) kill -TERM "$me" ;; esac
	done &
( while kill -0 "$me" 2>/dev/null; do sleep 2; done
  pkill -u "$(id -u)" -f "interface='org.kde.Shutdown'" ) &
exec plasmashell
EOF
}

# No screen lock (run as root, in the environment). Its person has no
# password, as nobody gave one, so a locked desktop could only be closed. As
# the system's defaults, for every user: Plasma's locker (neither by itself
# nor when asked: Kiosk), GNOME's (its schemas' defaults), Xfce's (xfconf's).
no_lock() {
	cat <<'EOF'
mkdir -p /etc/xdg /etc/xdg/xfce4/xfconf/xfce-perchannel-xml
printf '[Daemon]\nAutolock=false\nLockOnResume=false\n' >/etc/xdg/kscreenlockerrc
grep -q 'action/lock_screen' /etc/xdg/kdeglobals 2>/dev/null ||
	printf '\n[KDE Action Restrictions][$i]\naction/lock_screen=false\n' >>/etc/xdg/kdeglobals
cat >/etc/xdg/xfce4/xfconf/xfce-perchannel-xml/xfce4-screensaver.xml <<'X'
<?xml version="1.0" encoding="UTF-8"?>
<channel name="xfce4-screensaver" version="1.0">
  <property name="lock" type="empty"><property name="enabled" type="bool" value="false"/></property>
  <property name="saver" type="empty"><property name="enabled" type="bool" value="false"/></property>
</channel>
X
if [ -f /usr/share/glib-2.0/schemas/org.gnome.desktop.screensaver.gschema.xml ] && command -v glib-compile-schemas >/dev/null; then
	printf '[org.gnome.desktop.screensaver]\nlock-enabled=false\n\n[org.gnome.desktop.lockdown]\ndisable-lock-screen=true\n' \
		>/usr/share/glib-2.0/schemas/90_linoxs-no-lock.gschema.override
	glib-compile-schemas /usr/share/glib-2.0/schemas
fi
EOF
}

# Its entry among the programs: the name and icon of its Mac app (linoxs gui
# finds it by Exec; linoxs apps makes an app of it). Not shown inside the
# desktops themselves.
entry() {	# KIND NAME
	case "$1" in
	xfce) n=Xfce i=org.xfce.about ;; plasma) n="KDE Plasma" i=kde ;; gnome) n=GNOME i=org.gnome.Settings ;;
	esac
	printf '[Desktop Entry]\nType=Application\nName=%s (%s)\nComment=The %s desktop of %s, in one window\n' "$n" "$2" "$n" "$2"
	printf 'Exec=/usr/local/bin/linoxs-desktop\nIcon=%s\nCategories=System;\nNotShowIn=XFCE;KDE;GNOME;\n' "$i"
}

put_entry() {	# NAME KIND
	entry "$2" "$1" | "$X" env run -u root -i "$1" sh -c 'cat >/usr/share/applications/linoxs-desktop.desktop'
}

install_into() {	# NAME KIND
	echo "linoxs: installing $2 in $1; this takes a few minutes" >&2
	"$X" env run -u root "$1" sh -c "apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
		$(packages "$2" | tr '\n\t' '  ') >/tmp/linoxs-desktop.log 2>&1 || { tail -20 /tmp/linoxs-desktop.log; exit 1; }" \
		</dev/null || fail "installing $2 failed"
	session | "$X" env run -u root -i "$1" sh -c 'cat >/usr/local/bin/linoxs-desktop; chmod 755 /usr/local/bin/linoxs-desktop'
	plasma_inner | "$X" env run -u root -i "$1" sh -c 'cat >/usr/local/bin/linoxs-plasma-inner; chmod 755 /usr/local/bin/linoxs-plasma-inner'
	clipboard | "$X" env run -u root -i "$1" sh -c 'cat >/usr/local/bin/linoxs-clipboard; chmod 755 /usr/local/bin/linoxs-clipboard'
	gnome_session | "$X" env run -u root -i "$1" sh -c 'cat >/usr/local/bin/linoxs-gnome-session; chmod 755 /usr/local/bin/linoxs-gnome-session'
	no_lock | "$X" env run -u root -i "$1" sh
	echo "$2" | "$X" env run -u root -i "$1" sh -c 'cat >/etc/linoxs-desktop'
	echo "$2" >"$HOME_STORE/envs/$1/desktop"
	put_entry "$1" "$2" && : >"$HOME_STORE/envs/$1/desktop-v7"
	if [ "$2" = gnome ]; then "$X" env stop "$1" >/dev/null 2>&1 || true; fi	# its systemd, from the next start
	echo "linoxs: ready: linoxs desktop $1" >&2
}

# Desktops made before there was an entry (for the name and icon), a title in
# the session script, GNOME's Log Out and size, no screen lock, linoxs desktop -e for D-Bus, the GPU: once (desktop-v7)
up_to_date() {	# NAME
	name=$1
	[ ! -f "$HOME_STORE/envs/$name/desktop-v7" ] || return 0
	kind=$(cat "$HOME_STORE/envs/$name/desktop")
	echo "linoxs: bringing $name's desktop up to date" >&2
	"$X" env run -u root "$name" sh -c "command -v wl-copy >/dev/null && { [ $kind != gnome ] || command -v xclip >/dev/null; } &&
		ls /usr/share/vulkan/icd.d/virtio_icd*.json >/dev/null 2>&1 ||
		{ apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq wl-clipboard xclip mesa-vulkan-drivers >/dev/null 2>&1; }" </dev/null || true
	# Only if all of it went in is it done: otherwise again the next time
	session | "$X" env run -u root -i "$name" sh -c 'cat >/usr/local/bin/linoxs-desktop; chmod 755 /usr/local/bin/linoxs-desktop' &&
	clipboard | "$X" env run -u root -i "$name" sh -c 'cat >/usr/local/bin/linoxs-clipboard; chmod 755 /usr/local/bin/linoxs-clipboard' &&
	gnome_session | "$X" env run -u root -i "$name" sh -c 'cat >/usr/local/bin/linoxs-gnome-session; chmod 755 /usr/local/bin/linoxs-gnome-session' &&
	plasma_inner | "$X" env run -u root -i "$name" sh -c 'cat >/usr/local/bin/linoxs-plasma-inner; chmod 755 /usr/local/bin/linoxs-plasma-inner' &&
	no_lock | "$X" env run -u root -i "$name" sh &&
	put_entry "$name" "$kind" && : >"$HOME_STORE/envs/$name/desktop-v7"
}

[ $# -ge 1 ] || usage
case "$1" in
new)
	[ $# -ge 3 ] || usage
	name=$2 kind=$3; shift 3
	packages "$kind" >/dev/null
	init=""
	[ "$kind" = gnome ] && init="--init systemd"
	# The Mac's home folder and drives, at their own paths (decision 0024);
	# a --no-mac-files among the options comes later, and counts
	# shellcheck disable=SC2086
	"$X" env new "$name" debian:13 $init --mac-files "$@" || exit 1
	install_into "$name" "$kind" ;;
add)
	[ $# = 3 ] || usage
	packages "$3" >/dev/null
	[ -d "$HOME_STORE/envs/$2" ] || fail "$2: no such environment"
	if [ "$3" = gnome ] && ! grep -qx -e '--init=systemd' -e 'systemd' "$HOME_STORE/envs/$2/options" 2>/dev/null; then
		fail "GNOME needs systemd: make one with linoxs desktop new NAME gnome"
	fi
	install_into "$2" "$3" ;;
refresh)	# linoxs apps: a desktop's entry, if it has a desktop
	[ $# = 2 ] || usage
	[ ! -f "$HOME_STORE/envs/$2/desktop" ] || up_to_date "$2" ;;
-h|--help|help)
	usage ;;
*)
	# -e and --env-file go to linoxs gui, before or after NAME; their names
	# also to the session, which gives them to what D-Bus starts (decision 0019)
	name="" size="" names="" n=$#
	while [ "$n" -gt 0 ]; do
		a=$1; shift; n=$((n - 1))
		case $a in
		-e|--env|--env-file)
			[ "$n" -gt 0 ] || usage
			v=$1; shift; n=$((n - 1)) ;;
		-e?*) v=${a#-e} a=-e ;;
		--env=*) v=${a#--env=} a=-e ;;
		--env-file=*) v=${a#--env-file=} a=--env-file ;;
		-*) usage ;;
		*)
			if [ -z "$name" ]; then name=$a
			elif [ -z "$size" ]; then size=$a
			else usage
			fi
			continue ;;
		esac
		set -- "$@" "$a" "$v"
		if [ "$a" = --env-file ]; then
			[ -r "$v" ] || fail "$v: cannot read it"
			names="$names $(sed -n 's/^[[:space:]]*\([A-Za-z_][A-Za-z0-9_]*\).*/\1/p' "$v" | tr '\n' ' ')"
		else
			names="$names ${v%%=*}"
		fi
	done
	[ -n "$name" ] || usage
	size=${size:-1280x800}
	case "$size" in *x*) ;; *) usage ;; esac
	[ -f "$HOME_STORE/envs/$name/desktop" ] ||
		fail "$name has no desktop; linoxs desktop add $name xfce|plasma|gnome"
	up_to_date "$name"
	case $(cat "$HOME_STORE/envs/$name/desktop") in xfce) t=Xfce ;; plasma) t="KDE Plasma" ;; gnome) t=GNOME ;; *) t=Desktop ;; esac
	# The title also from here: a compositor with file capabilities
	# (KWin) does not let linoxs read it from its own variables
	exec "$X" gui "$@" -e "LINOXS_DESKTOP_ENV=${names# }" -e "W=${size%x*}" -e "H=${size#*x}" -e LINOXS_SPLIT=0 \
		-e "LINOXS_WINDOW_TITLE=$t: $name" "$name" /usr/local/bin/linoxs-desktop ;;
esac
