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
	xfce) echo "xfce4 xfce4-terminal mousepad thunar labwc wl-clipboard dbus dbus-x11 adwaita-icon-theme fonts-dejavu-core librsvg2-common" ;;
	plasma) echo "--no-install-recommends plasma-desktop plasma-workspace kwin-wayland konsole dolphin systemsettings breeze
		breeze-icon-theme kde-style-breeze qt6-wayland qml6-module-org-kde-kirigami plasma-workspace-wallpapers dbus
		dbus-user-session xwayland fonts-noto-core librsvg2-common libgl1-mesa-dri wl-clipboard" ;;
	gnome) echo "--no-install-recommends gnome-shell gnome-session gnome-terminal nautilus gnome-control-center
		gnome-text-editor dbus-user-session dbus-x11 xwayland adwaita-icon-theme fonts-cantarell librsvg2-common
		libgl1-mesa-dri gsettings-desktop-schemas systemd systemd-sysv libpam-systemd cage wl-clipboard xclip" ;;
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
# their own
/usr/local/bin/linoxs-clipboard "$kind" "$WAYLAND_DISPLAY" </dev/null >/dev/null 2>&1 &
case $kind in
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

# Text copied on one side is put on the other: our compositor (the Mac's
# clipboard) and the desktop's own, both through wlr-data-control, which
# wl-paste and wl-copy use. What was last copied either way is not copied
# back. GNOME's has none: its X server's selection, which it shares.
clipboard() {
	cat <<'EOF'
#!/bin/sh
# Made by linoxs desktop: the clipboard between the Mac and the desktop.
#   linoxs-clipboard KIND OUTER          the bridge, from the session script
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
kind=$1 outer=$2
: >"$last"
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
	KDE_SESSION_VERSION XDG_MENU_PREFIX QT_QPA_PLATFORM QT_QUICK_BACKEND 2>/dev/null
kbuildsycoca6 >/dev/null 2>&1
/usr/lib/*/libexec/kactivitymanagerd >/dev/null 2>&1 &
kded6 >/dev/null 2>&1 &
exec plasmashell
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
	entry "$2" "$1" | "$X" run -u root -i "$1" sh -c 'cat >/usr/share/applications/linoxs-desktop.desktop'
}

install_into() {	# NAME KIND
	echo "linoxs: installing $2 in $1; this takes a few minutes" >&2
	"$X" run -u root "$1" sh -c "apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
		$(packages "$2" | tr '\n\t' '  ') >/tmp/linoxs-desktop.log 2>&1 || { tail -20 /tmp/linoxs-desktop.log; exit 1; }" \
		</dev/null || fail "installing $2 failed"
	session | "$X" run -u root -i "$1" sh -c 'cat >/usr/local/bin/linoxs-desktop; chmod 755 /usr/local/bin/linoxs-desktop'
	plasma_inner | "$X" run -u root -i "$1" sh -c 'cat >/usr/local/bin/linoxs-plasma-inner; chmod 755 /usr/local/bin/linoxs-plasma-inner'
	clipboard | "$X" run -u root -i "$1" sh -c 'cat >/usr/local/bin/linoxs-clipboard; chmod 755 /usr/local/bin/linoxs-clipboard'
	echo "$2" | "$X" run -u root -i "$1" sh -c 'cat >/etc/linoxs-desktop'
	echo "$2" >"$HOME_STORE/envs/$1/desktop"
	put_entry "$1" "$2" && : >"$HOME_STORE/envs/$1/desktop-v2"
	if [ "$2" = gnome ]; then "$X" stop "$1" >/dev/null 2>&1 || true; fi	# its systemd, from the next start
	echo "linoxs: ready: linoxs desktop $1" >&2
}

# Desktops made before there was an entry, for the name and icon, and a title
# in the session script: both, once
up_to_date() {	# NAME
	name=$1
	[ ! -f "$HOME_STORE/envs/$name/desktop-v2" ] || return 0
	kind=$(cat "$HOME_STORE/envs/$name/desktop")
	echo "linoxs: bringing $name's desktop up to date (the clipboard, its name)" >&2
	"$X" run -u root "$name" sh -c "command -v wl-copy >/dev/null && { [ $kind != gnome ] || command -v xclip >/dev/null; } ||
		{ apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq wl-clipboard xclip >/dev/null 2>&1; }" </dev/null || true
	session | "$X" run -u root -i "$name" sh -c 'cat >/usr/local/bin/linoxs-desktop; chmod 755 /usr/local/bin/linoxs-desktop' || true
	clipboard | "$X" run -u root -i "$name" sh -c 'cat >/usr/local/bin/linoxs-clipboard; chmod 755 /usr/local/bin/linoxs-clipboard' || true
	put_entry "$name" "$kind" && : >"$HOME_STORE/envs/$name/desktop-v2"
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
refresh)	# linoxs apps: a desktop's entry, if it has a desktop
	[ $# = 2 ] || usage
	[ ! -f "$HOME_STORE/envs/$2/desktop" ] || up_to_date "$2" ;;
-h|--help|help)
	usage ;;
*)
	name=$1 size=${2:-1280x800}
	case "$size" in *x*) ;; *) usage ;; esac
	[ -f "$HOME_STORE/envs/$name/desktop" ] ||
		fail "$name has no desktop; linoxs desktop add $name xfce|plasma|gnome"
	up_to_date "$name"
	case $(cat "$HOME_STORE/envs/$name/desktop") in xfce) t=Xfce ;; plasma) t="KDE Plasma" ;; gnome) t=GNOME ;; *) t=Desktop ;; esac
	# The title also from here: a compositor with file capabilities
	# (KWin) does not let linoxs read it from its own variables
	exec "$X" gui -e "W=${size%x*}" -e "H=${size#*x}" -e LINOXS_SPLIT=0 -e "LINOXS_WINDOW_TITLE=$t: $name" "$name" /usr/local/bin/linoxs-desktop ;;
esac
