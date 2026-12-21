# SPDX-License-Identifier: GPL-2.0
# Prelude prepended to every workload script; runs inside the guest under sh.
#
# A workload reports through marker lines on stdout, never its exit status:
#   LINOXS_VERDICT=PASS|FAIL <reason>   exactly one, last thing it prints
#   LINOXS_CORE_NS=<n>                  timed core section, baselines only
#   LINOXS_METRIC <name>=<value>        anything else worth keeping
# The driver treats a missing verdict as FAIL (truncated or crashed run).

set -u

pass() { echo "LINOXS_VERDICT=PASS $*"; exit 0; }
fail() { echo "LINOXS_VERDICT=FAIL $*"; exit 0; }
metric() { echo "LINOXS_METRIC $1=$2"; }

now_ns() {
	# busybox and some minimal images lack %N; fall back to seconds.
	t=$(date +%s%N 2>/dev/null)
	case "$t" in *N) echo "$(date +%s)000000000" ;; *) echo "$t" ;; esac
}

# apt_install pkg...: quiet install, fails the workload if it cannot.
apt_install() {
	# Pre-built offline guests (the UML probe image) already have them.
	dpkg -s "$@" >/dev/null 2>&1 && return 0
	export DEBIAN_FRONTEND=noninteractive
	# Pre-size apt's cache map: apt grows it with mremap, which fails under
	# Carrick ("Dynamic MMap ran out of room"). Harmless on a real kernel.
	echo 'APT::Cache-Start "268435456";' >/etc/apt/apt.conf.d/99linoxs-cache 2>/dev/null
	apt-get update -qq >/dev/null 2>&1 || fail "apt-get update failed (network?)"
	apt-get install -y -qq --no-install-recommends "$@" >/dev/null 2>&1 ||
		fail "apt-get install $* failed"
}

# unmask_proc: undo the runtime's /proc masking (read-only /proc/sys, files
# covered by other mounts), as Docker's --privileged does. Without it dockerd
# cannot enable forwarding and the kernel refuses new proc mounts (bwrap).
# A no-op where nothing is masked.
unmask_proc() {
	for m in $(awk '$2 ~ "^/proc/" { print $2 }' /proc/self/mounts | sort -r); do
		umount -l "$m" 2>/dev/null
	done
	metric proc_masks_left "$(awk '$2 ~ "^/proc/"' /proc/self/mounts | wc -l)"
}

# core cmd...: run the measured part. With LINOXS_STRACE=1 it runs under
# strace -c -f instead, to count syscalls (timing is then meaningless).
core() {
	if [ "${LINOXS_STRACE:-0}" = 1 ]; then
		command -v strace >/dev/null 2>&1 || apt_install strace
		strace -f -c -o /tmp/linoxs-strace "$@"
		rc=$?
		echo "LINOXS_STRACE_BEGIN"
		cat /tmp/linoxs-strace
		echo "LINOXS_STRACE_END"
		return $rc
	fi
	t0=$(now_ns)
	"$@"
	rc=$?
	echo "LINOXS_CORE_NS=$(( $(now_ns) - t0 ))"
	return $rc
}

# ---- workload follows ----
