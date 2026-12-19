40 test runs; load average before each: median 3.9, highest 4.3

### netmac

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| net_mac_from_server | Gbit/s | higher | 62.6 | 62.6 | 23.1 | 25 | 2.72x | 2.50x |
| net_mac_to_server | Gbit/s | higher | 65.2 | 78.7 | 51.7 | 46.7 | 1.26x | 1.68x |
| net_mac_round_trip | us | lower | 39.9 | 38.8 | 72.4 | 74.7 | 1.81x | 1.93x |
| net_mac_new_connection | us | lower | 129 | 114 | 238 | 248 | 1.84x | 2.17x |

### webmac

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| web_mac_1k | req/s | higher | 28,742 | 78,218 | 41,906 ±14% | 50,348 | 0.69x | 1.55x |
| web_mac_1k_new_conn | req/s | higher | 12,405 | 21,123 | 15,041 | 14,621 | 0.82x | 1.44x |

### Failures

