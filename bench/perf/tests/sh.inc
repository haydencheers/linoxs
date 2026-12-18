# sourced by the .sh tests
m() { echo "M $1 $2 $3 $4"; }		# name value unit up|down
# No process is started to read the clock or to wait, and no $(...) is used on
# a shell builtin: under Carrick that comes back empty.
exec 9< <(exec sleep 1000 2>/dev/null)
nap() { read -t 0.05 -u 9; true; }		# sleep without a process
took() {	# took NAME COUNT CMD...: microseconds per run of CMD
	_n=$1 _c=$2; shift 2; _s=${EPOCHREALTIME/[.,]/}; _i=0
	while [ $_i -lt $_c ]; do "$@" >/dev/null 2>/tmp/err || { echo "$_n failed: $(tail -3 /tmp/err)" >&2; return 1; }; _i=$((_i + 1)); done
	_e=${EPOCHREALTIME/[.,]/}; m $_n $(( (_e - _s) / _c )) us down
}
wrk_() {	# wrk_ NAME UNIT URL [wrk options]
	_n=$1; shift
	_r=$(wrk -t1 -c32 -d2s "$@") || return 1
	if echo "$_r" | grep -q 'Non-2xx'; then echo "$_n: errors: $_r" >&2; return 1; fi
	m $_n "$(echo "$_r" | awk '/Requests\/sec/{print $2}')" req/s up
}
up() {	# up PORT: wait for a server on loopback
	_i=0; until (exec 3<>/dev/tcp/127.0.0.1/$1) 2>/dev/null; do nap; _i=$((_i + 1)); [ $_i = 300 ] && { echo "no server on $1" >&2; exit 1; }; done
}
