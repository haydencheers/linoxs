# image: golang:1.23-bookworm
# kind: baseline
# privileged: no
#
# Static Go HTTP server plus an in-guest load generator over loopback:
# 50 keep-alive clients, 50,000 requests. Exercises the scheduler, futexes,
# epoll and TCP. (Port publishing to the Mac is tested separately later.)

mkdir -p /tmp/h && cd /tmp/h || fail "no /tmp"
cat >main.go <<'EOF'
package main

import (
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"sync"
	"time"
)

func main() {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		fmt.Println("listen:", err)
		os.Exit(1)
	}
	go http.Serve(ln, http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		io.WriteString(w, "hello\n")
	}))
	url := "http://" + ln.Addr().String() + "/"
	const clients, total = 50, 50000
	tr := &http.Transport{MaxIdleConnsPerHost: clients}
	c := &http.Client{Transport: tr}
	var wg sync.WaitGroup
	var mu sync.Mutex
	errs := 0
	start := time.Now()
	for i := 0; i < clients; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for j := 0; j < total/clients; j++ {
				resp, err := c.Get(url)
				if err != nil {
					mu.Lock(); errs++; mu.Unlock()
					continue
				}
				io.Copy(io.Discard, resp.Body)
				resp.Body.Close()
			}
		}()
	}
	wg.Wait()
	el := time.Since(start)
	fmt.Printf("LINOXS_METRIC requests_per_s=%.0f\n", float64(total)/el.Seconds())
	fmt.Printf("LINOXS_METRIC errors=%d\n", errs)
	if errs > 0 {
		os.Exit(1)
	}
}
EOF
CGO_ENABLED=0 go build -o h main.go || fail "go build failed"
core ./h || fail "load test had errors"
pass "measured"
