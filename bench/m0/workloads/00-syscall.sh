# image: golang:1.23-bookworm
# kind: baseline
# privileged: no
#
# Cost of a trivial syscall (getppid via RawSyscall: one svc, no Go runtime
# involvement). This is the number M1's trap round trip is compared with.

mkdir -p /tmp/sc && cd /tmp/sc || fail "no /tmp"
cat >main.go <<'EOF'
package main

import (
	"fmt"
	"runtime"
	"sort"
	"syscall"
	"time"
)

func main() {
	runtime.LockOSThread()
	const total = 1000000
	const batches = 20
	per := make([]float64, 0, batches)
	for b := 0; b < batches; b++ {
		t := time.Now()
		for i := 0; i < total/batches; i++ {
			syscall.RawSyscall(syscall.SYS_GETPPID, 0, 0, 0)
		}
		per = append(per, float64(time.Since(t).Nanoseconds())/float64(total/batches))
	}
	sort.Float64s(per)
	fmt.Printf("LINOXS_METRIC getppid_ns_median_of_batches=%.1f\n", per[len(per)/2])
	fmt.Printf("LINOXS_METRIC getppid_ns_min_batch=%.1f\n", per[0])
	fmt.Printf("LINOXS_METRIC calls=%d\n", total)
}
EOF
CGO_ENABLED=0 go build -o sc main.go || fail "go build failed"
core ./sc || fail "benchmark exited non-zero"
pass "measured"
