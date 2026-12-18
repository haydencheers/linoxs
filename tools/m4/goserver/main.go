// goserver: a small static Go HTTP server for the linoxs M4 exit test.
//
//	goserver [-addr :8080]    serve until killed
//	goserver -selftest        serve on 127.0.0.1, fetch from itself with
//	                          concurrent clients, print what came back, exit
package main

import (
	"flag"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"runtime"
	"sync"
	"time"
)

func handler(w http.ResponseWriter, r *http.Request) {
	fmt.Fprintf(w, "hello from Go %s on %s/%s, path %s\n",
		runtime.Version(), runtime.GOOS, runtime.GOARCH, r.URL.Path)
}

func main() {
	addr := flag.String("addr", ":8080", "listen address")
	self := flag.Bool("selftest", false, "serve, fetch from ourselves, exit")
	flag.Parse()

	http.HandleFunc("/", handler)
	if !*self {
		fmt.Printf("listening on %s\n", *addr)
		if err := http.ListenAndServe(*addr, nil); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		return
	}

	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		fmt.Fprintln(os.Stderr, "listen:", err)
		os.Exit(1)
	}
	go http.Serve(ln, nil)
	url := "http://" + ln.Addr().String() + "/selftest"

	// One request, shown; then 200 more from 8 goroutines, counted.
	resp, err := http.Get(url)
	if err != nil {
		fmt.Fprintln(os.Stderr, "get:", err)
		os.Exit(1)
	}
	body, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	fmt.Print(string(body))

	start := time.Now()
	var wg sync.WaitGroup
	var mu sync.Mutex
	ok := 0
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < 25; i++ {
				r, err := http.Get(url)
				if err != nil {
					continue
				}
				io.Copy(io.Discard, r.Body)
				r.Body.Close()
				if r.StatusCode == 200 {
					mu.Lock()
					ok++
					mu.Unlock()
				}
			}
		}()
	}
	wg.Wait()
	fmt.Printf("concurrent: %d/200 ok in %v (GOMAXPROCS %d, NumCPU %d)\n",
		ok, time.Since(start).Round(time.Millisecond), runtime.GOMAXPROCS(0), runtime.NumCPU())
	if ok != 200 {
		os.Exit(1)
	}
}
