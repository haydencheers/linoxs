// SPDX-License-Identifier: GPL-2.0
import com.sun.net.httpserver.HttpServer;
import java.net.*;
import java.net.http.*;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.stream.*;

/** Java on one JVM: JIT-compiled maths, garbage collection, threads, files, HTTP. */
public class Bench {
    static void metric(String n, double v, String u, String b) {
        System.out.printf(Locale.ROOT, "M java_%s %.6g %s %s%n", n, v, u, b);
    }
    interface Job { void run() throws Exception; }
    static double ms(Job j) throws Exception {
        long t = System.nanoTime();
        j.run();
        return (System.nanoTime() - t) / 1e6;
    }
    static double matrix(int n) {
        double[][] a = new double[n][n], b = new double[n][n], c = new double[n][n];
        for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) { a[i][j] = i + j; b[i][j] = i - j; }
        for (int i = 0; i < n; i++) for (int k = 0; k < n; k++) for (int j = 0; j < n; j++) c[i][j] += a[i][k] * b[k][j];
        return c[n / 2][n / 3];
    }
    static volatile Object sink;

    public static void main(String[] a) throws Exception {
        matrix(200);
        metric("matrix", ms(() -> sink = matrix(900)), "ms", "down");
        metric("gc_churn", ms(() -> {
            Map<Integer, byte[]> live = new HashMap<>();
            for (int i = 0; i < 3_000_000; i++) live.put(i % 50_000, new byte[256 + i % 512]);
            sink = live;
        }), "ms", "down");
        metric("sort_parallel", ms(() -> sink = new Random(1).ints(6_000_000).parallel().sorted().toArray()), "ms", "down");
        metric("threads_10k_virtual", ms(() -> {
            try (var ex = Executors.newVirtualThreadPerTaskExecutor()) {
                for (int i = 0; i < 10_000; i++) ex.submit(() -> { Thread.sleep(1); return 1; });
            }
        }), "ms", "down");
        metric("threads_1k_platform", ms(() -> {
            List<Thread> ts = new ArrayList<>();
            for (int i = 0; i < 1000; i++) ts.add(Thread.ofPlatform().start(() -> sink = 1));
            for (Thread t : ts) t.join();
        }), "ms", "down");
        Path d = Files.createTempDirectory("jb");
        metric("files_2k", ms(() -> {
            for (int i = 0; i < 2000; i++) Files.writeString(d.resolve("f" + i), "hello " + i);
            for (int i = 0; i < 2000; i++) sink = Files.readString(d.resolve("f" + i));
        }), "ms", "down");
        System.setProperty("sun.net.httpserver.nodelay", "true");
        HttpServer s = HttpServer.create(new InetSocketAddress("127.0.0.1", 0), 100);
        s.setExecutor(Executors.newFixedThreadPool(8));
        s.createContext("/", x -> { byte[] r = new byte[512]; x.sendResponseHeaders(200, r.length); x.getResponseBody().write(r); x.close(); });
        s.start();
        URI u = URI.create("http://127.0.0.1:" + s.getAddress().getPort() + "/");
        try (HttpClient c = HttpClient.newBuilder().version(HttpClient.Version.HTTP_1_1).build();
             var ex = Executors.newFixedThreadPool(16)) {
            HttpRequest q = HttpRequest.newBuilder(u).build();
            int n = 8000;
            double t = ms(() -> {
                List<Future<Integer>> f = new ArrayList<>();
                for (int i = 0; i < n; i++) f.add(ex.submit(() -> c.send(q, HttpResponse.BodyHandlers.ofByteArray()).statusCode()));
                for (var x : f) if (x.get() != 200) throw new IllegalStateException();
            });
            metric("http", n / t * 1000, "req/s", "up");
        }
        s.stop(0);
        System.exit(0);
    }
}
