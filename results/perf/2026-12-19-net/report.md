40 test runs; load average before each: median 2.7, highest 4.5

### netmac

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| net_mac_from_server | Gbit/s | higher | 8.7 ±10% | 8.45 ±14% | 23.6 ±14% | 24.7 | 0.37x | 0.34x |
| net_mac_to_server | Gbit/s | higher | 10.8 | 17.3 | 53.9 | 46.1 | 0.20x | 0.37x |
| net_mac_round_trip | us | lower | 51.6 | 36 | 73.1 | 75.9 | 1.42x | 2.11x |
| net_mac_new_connection | us | lower | 146 | 147 | 239 | 246 | 1.63x | 1.68x |

### webmac

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| web_mac_1k | req/s | higher | 36,930 | 78,329 | 43,208 ±16% | 52,152 | 0.85x | 1.50x |
| web_mac_1k_new_conn | req/s | higher | 7,836 | 8,517 | 15,181 | 14,634 | 0.52x | 0.58x |

### Failures

