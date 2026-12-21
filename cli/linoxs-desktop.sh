#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# linoxs desktop: a whole Linux desktop, Xfce, KDE Plasma or GNOME, in one
# window of the Mac. linoxs runs it as `linoxs desktop ...`.
#
#   linoxs desktop new NAME xfce|plasma|gnome [--size SIZE]
#       an environment from debian:13 with that desktop (GNOME: with systemd,
#       which it needs); takes a few minutes and about 1.5 to 3 GB
#   linoxs desktop NAME [WIDTHxHEIGHT]
#       open it: the desktop runs inside one window, as you on the Mac
#   linoxs desktop add NAME xfce|plasma|gnome
#       the same in an environment that is there already (Debian or Ubuntu)
#
# Each desktop draws with the processor, and is nested in the window: it is
# a Linux desktop with its own panels and windows, not Mac windows.
set -eu
X="$(dirname "$0")/linoxs"
HOME_STORE="${LINOXS_HOME:-$HOME/.linoxs}"

usage() {
	echo "usage: linoxs desktop new NAME xfce|plasma|gnome [--size SIZE]" >&2
	echo "       linoxs desktop add NAME xfce|plasma|gnome" >&2
	echo "       linoxs desktop NAME [WIDTHxHEIGHT]" >&2
	exit 2
}
fail() { echo "linoxs: $*" >&2; exit 1; }

packages() {
	case "$1" in
	xfce) echo "xfce4 xfce4-terminal mousepad thunar labwc dbus dbus-x11 adwaita-icon-theme fonts-dejavu-core librsvg2-common" ;;
	plasma) echo "--no-install-recommends plasma-desktop plasma-workspace kwin-wayland konsole dolphin systemsettings breeze
		breeze-icon-theme kde-style-breeze qt6-wayland qml6-module-org-kde-kirigami plasma-workspace-wallpapers dbus
		dbus-user-session xwayland fonts-noto-core librsvg2-common libgl1-mesa-dri" ;;
	gnome) echo "--no-install-recommends gnome-shell gnome-session gnome-terminal nautilus gnome-control-center
		gnome-text-editor dbus-user-session dbus-x11 xwayland adwaita-icon-theme fonts-cantarell librsvg2-common
		libgl1-mesa-dri gsettings-desktop-schemas systemd systemd-sysv libpam-systemd cage" ;;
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
export LANG="${LANG:-C.UTF-8}"	# GNOME's Terminal will not start without UTF-8
case "${1:-$(cat /etc/linoxs-desktop)}" in
xfce)
	export WLR_RENDERER=pixman WLR_BACKENDS=wayland XDG_CURRENT_DESKTOP=XFCE
	exec startxfce4 --wayland ;;
plasma)
	export XDG_CURRENT_DESKTOP=KDE KDE_FULL_SESSION=true KDE_SESSION_VERSION=6 XDG_MENU_PREFIX=plasma-
	export KWIN_COMPOSE=Q QT_QUICK_BACKEND=software LANG=${LANG:-C.UTF-8}
	exec kwin_wayland --wayland-display "$WAYLAND_DISPLAY" --socket wayland-kde --width "$W" --height "$H" \
		--xwayland --exit-with-session /usr/local/bin/linoxs-plasma-inner ;;
gnome)
	# GNOME's nested mode draws in an X11 window. Here that is a window of
	# cage, a compositor that shows one program filling its own window, with
	# an X server of its own (through linoxs's own X, GNOME fails to start
	# half the time, and in a plain X window of its own it crashes X)
	unset DISPLAY
	export WLR_RENDERER=pixman WLR_BACKENDS=wayland
	export MUTTER_DEBUG_DUMMY_MODE_SPECS="${W}x${H}" XDG_CURRENT_DESKTOP=GNOME
	# a session bus of its own: what it starts (Terminal) then finds GNOME,
	# not the Mac's windows
	exec cage -- dbus-run-session -- gnome-shell --nested --wayland ;;
esac
echo "linoxs desktop: no desktop here" >&2
exit 1
EOF
}

plasma_inner() {
	cat <<'EOF'
#!/bin/sh
# Made by linoxs desktop: Plasma's own part, inside KWin
dbus-update-activation-environment WAYLAND_DISPLAY DISPLAY XDG_CURRENT_DESKTOP KDE_FULL_SESSION \
	KDE_SESSION_VERSION XDG_MENU_PREFIX QT_QPA_PLATFORM QT_QUICK_BACKEND 2>/dev/null
kbuildsycoca6 >/dev/null 2>&1
/usr/lib/*/libexec/kactivitymanagerd >/dev/null 2>&1 &
kded6 >/dev/null 2>&1 &
exec plasmashell
EOF
}

install_into() {	# NAME KIND
	echo "linoxs: installing $2 in $1; this takes a few minutes" >&2
	"$X" run -u root "$1" sh -c "apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
		$(packages "$2" | tr '\n\t' '  ') >/tmp/linoxs-desktop.log 2>&1 || { tail -20 /tmp/linoxs-desktop.log; exit 1; }" \
		</dev/null || fail "installing $2 failed"
	session | "$X" run -u root -i "$1" sh -c 'cat >/usr/local/bin/linoxs-desktop; chmod 755 /usr/local/bin/linoxs-desktop'
	plasma_inner | "$X" run -u root -i "$1" sh -c 'cat >/usr/local/bin/linoxs-plasma-inner; chmod 755 /usr/local/bin/linoxs-plasma-inner'
	echo "$2" | "$X" run -u root -i "$1" sh -c 'cat >/etc/linoxs-desktop'
	echo "$2" >"$HOME_STORE/envs/$1/desktop"
	if [ "$2" = gnome ]; then "$X" stop "$1" >/dev/null 2>&1 || true; fi	# its systemd, from the next start
	echo "linoxs: ready: linoxs desktop $1" >&2
}

[ $# -ge 1 ] || usage
case "$1" in
new)
	[ $# -ge 3 ] || usage
	name=$2 kind=$3; shift 3
	packages "$kind" >/dev/null
	init=""
	[ "$kind" = gnome ] && init="--init systemd"
	# shellcheck disable=SC2086
	"$X" create "$name" --image debian:13 $init "$@" || exit 1
	install_into "$name" "$kind" ;;
add)
	[ $# = 3 ] || usage
	packages "$3" >/dev/null
	[ -d "$HOME_STORE/envs/$2" ] || fail "$2: no such environment"
	if [ "$3" = gnome ] && ! grep -qx -e '--init=systemd' -e 'systemd' "$HOME_STORE/envs/$2/options" 2>/dev/null; then
		fail "GNOME needs systemd: make one with linoxs desktop new NAME gnome"
	fi
	install_into "$2" "$3" ;;
-h|--help|help)
	usage ;;
*)
	name=$1 size=${2:-1280x800}
	case "$size" in *x*) ;; *) usage ;; esac
	[ -f "$HOME_STORE/envs/$name/desktop" ] ||
		fail "$name has no desktop; linoxs desktop add $name xfce|plasma|gnome"
	exec "$X" gui -e "W=${size%x*}" -e "H=${size#*x}" "$name" /usr/local/bin/linoxs-desktop ;;
esac
