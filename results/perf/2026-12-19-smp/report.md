192 test runs; load average before each: median 3.9, highest 7.0

### start

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| start_true | ms | lower | 269 ±17% (3 runs) | 441 (3 runs) | 568 (3 runs) | 578 (3 runs) | 2.11x | 1.31x |

### micro

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| control_compute | ms | lower | 432 (3 runs) | 435 (3 runs) | 435 (3 runs) | 441 (3 runs) | 1.01x | 1.01x |
| first_touch_256MiB | ms | lower | 48.1 (3 runs) | 48.4 (3 runs) | 49.8 (3 runs) | 49.3 (3 runs) | 1.04x | 1.02x |
| control_memcpy | GB/s | higher | 47.5 (3 runs) | 47.2 (3 runs) | 47.7 (3 runs) | 47.7 (3 runs) | 1.00x | 0.99x |
| syscall_getppid | ns | lower | 773 (3 runs) | 796 (3 runs) | 73.6 (3 runs) | 73.4 (3 runs) | 0.10x | 0.09x |
| clock_gettime | ns | lower | 12.8 (3 runs) | 12.6 (3 runs) | 12.2 (3 runs) | 12.3 (3 runs) | 0.95x | 0.97x |
| read_64KiB_dev_zero | us | lower | 1.34 (3 runs) | 1.32 (3 runs) | 2.36 (3 runs) | 2.36 (3 runs) | 1.77x | 1.79x |
| mmap_touch_munmap | us | lower | 4.35 (3 runs) | 4.6 (3 runs) | 1.17 (3 runs) | 1.16 (3 runs) | 0.27x | 0.25x |
| thread_ping_pong | us | lower | 5.3 (3 runs) | 3.94 (3 runs) | 20.2 (3 runs) | 20.2 (3 runs) | 3.82x | 5.13x |
| fork_wait | us | lower | 56.6 (3 runs) | 70.6 (3 runs) | 68.6 (3 runs) | 70.2 (3 runs) | 1.21x | 0.99x |
| fork_exec_wait | us | lower | 156 (3 runs) | 176 (3 runs) | 167 (3 runs) | 172 (3 runs) | 1.07x | 0.98x |
| pipe_ping_pong | us | lower | 3.88 (3 runs) | 2.96 (3 runs) | 12.1 (3 runs) | 20 (3 runs) | 3.12x | 6.74x |

### disk_image

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| rootfs_write | MB/s | higher | 12,957 (3 runs) | 12,840 (3 runs) | 3,840 (3 runs) | 3,742 (3 runs) | 3.37x | 3.43x |
| rootfs_read | MB/s | higher | 25,368 (3 runs) | 25,411 (3 runs) | 16,990 (3 runs) | 16,380 (3 runs) | 1.49x | 1.55x |
| rootfs_random_read_4k | op/s | higher | 828,369 (3 runs) | 820,221 (3 runs) | 1,628,480 (3 runs) | 1,631,900 (3 runs) | 0.51x | 0.50x |
| rootfs_write_4k_fsync | op/s | higher | 451,099 (3 runs) | 474,121 (3 runs) | 13,977 ±14% (3 runs) | 14,581 (3 runs) | 32.27x | 32.52x |
| rootfs_create_small | files/s | higher | 212,399 (3 runs) | 205,215 (3 runs) | 100,342 (3 runs) | 98,966 (3 runs) | 2.12x | 2.07x |
| rootfs_stat | op/s | higher | 1,007,530 (3 runs) | 998,475 (3 runs) | 4,552,260 (3 runs) | 4,586,090 (3 runs) | 0.22x | 0.22x |
| rootfs_read_small | files/s | higher | 317,881 (3 runs) | 309,148 (3 runs) | 1,318,610 (3 runs) | 1,331,070 (3 runs) | 0.24x | 0.23x |
| rootfs_delete_small | files/s | higher | 480,994 ±14% (3 runs) | 636,498 (3 runs) | 739,774 (3 runs) | 733,683 (3 runs) | 0.65x | 0.87x |

### disk_mac

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| mac_dir_write | MB/s | higher | 3,226 (3 runs) | 3,137 (3 runs) | 2,238 (3 runs) | 2,219 (3 runs) | 1.44x | 1.41x |
| mac_dir_read | MB/s | higher | 40,455 (3 runs) | 40,472 (3 runs) | 33,458 (3 runs) | 32,981 (3 runs) | 1.21x | 1.23x |
| mac_dir_random_read_4k | op/s | higher | 825,381 (3 runs) | 800,195 (3 runs) | 1,710,980 (3 runs) | 1,706,790 (3 runs) | 0.48x | 0.47x |
| mac_dir_write_4k_fsync | op/s | higher | 41,919 (3 runs) | 41,166 (3 runs) | 10,887 (3 runs) | 11,420 (3 runs) | 3.85x | 3.60x |
| mac_dir_create_small | files/s | higher | 15,295 (3 runs) | 15,324 (3 runs) | 4,545 (3 runs) | 4,558 (3 runs) | 3.37x | 3.36x |
| mac_dir_stat | op/s | higher | 186,110 (3 runs) | 191,724 (3 runs) | 115,300 (3 runs) | 115,778 (3 runs) | 1.61x | 1.66x |
| mac_dir_read_small | files/s | higher | 35,694 (3 runs) | 34,475 ±11% (3 runs) | 7,570 (3 runs) | 7,611 (3 runs) | 4.72x | 4.53x |
| mac_dir_delete_small | files/s | higher | 18,733 (3 runs) | 19,246 (3 runs) | 10,155 (3 runs) | 10,463 (3 runs) | 1.84x | 1.84x |

### tree

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| image_read_first | ms | lower | 454 (3 runs) | 301 (3 runs) | 350 (3 runs) | 345 (3 runs) | 0.77x | 1.15x |
| image_read_again | ms | lower | 198 (3 runs) | 148 (3 runs) | 123 (3 runs) | 95.1 (3 runs) | 0.62x | 0.64x |

### netloop

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| net_loop_from_server | Gbit/s | higher | 152 (3 runs) | 268 (3 runs) | 67.9 (3 runs) | 133 (3 runs) | 2.24x | 2.01x |
| net_loop_to_server | Gbit/s | higher | 138 (3 runs) | 224 (3 runs) | 75.6 (3 runs) | 200 ±16% (3 runs) | 1.82x | 1.12x |
| net_loop_round_trip | us | lower | 5.04 (3 runs) | 4.15 (3 runs) | 24.1 (3 runs) | 23.9 (3 runs) | 4.78x | 5.77x |
| net_loop_new_connection | us | lower | 32.8 (3 runs) | 36.9 (3 runs) | 39.8 (3 runs) | 62.4 (3 runs) | 1.21x | 1.69x |

### nginx

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| nginx_1k | req/s | higher | 59,191 (3 runs) | 143,631 (3 runs) | 160,178 (3 runs) | 327,355 ±11% (3 runs) | 0.37x | 0.44x |
| nginx_1k_new_conn | req/s | higher | 31,956 (3 runs) | 49,126 (3 runs) | 60,313 (3 runs) | 79,125 (3 runs) | 0.53x | 0.62x |
| nginx_1m | req/s | higher | 3,636 (3 runs) | 3,752 (3 runs) | 9,656 (3 runs) | 12,800 (3 runs) | 0.38x | 0.29x |

### apache

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| apache_1k | req/s | higher | 35,854 (3 runs) | 82,358 (3 runs) | 64,567 (3 runs) | 158,751 (3 runs) | 0.56x | 0.52x |
| apache_1k_new_conn | req/s | higher | 15,708 (3 runs) | 42,944 (3 runs) | 28,343 (3 runs) | 78,037 (3 runs) | 0.55x | 0.55x |

### java

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| java_startup | ms | lower | 16.2 (3 runs) | 17.3 (3 runs) | 17.1 (3 runs) | 17.5 (3 runs) | 1.05x | 1.01x |
| java_javac | ms | lower | 548 (3 runs) | 287 (3 runs) | 535 (3 runs) | 286 (3 runs) | 0.98x | 1.00x |
| java_matrix | ms | lower | 221 (3 runs) | 226 (3 runs) | 228 (3 runs) | 235 (3 runs) | 1.03x | 1.04x |
| java_gc_churn | ms | lower | 866 (3 runs) | 283 (3 runs) | 855 (3 runs) | 271 (3 runs) | 0.99x | 0.96x |
| java_sort_parallel | ms | lower | 401 (3 runs) | 456 (3 runs) | 521 (3 runs) | 452 (3 runs) | 1.30x | 0.99x |
| java_threads_10k_virtual | ms | lower | 124 ±13% (3 runs) | 55.9 ±13% (3 runs) | 80.4 ±19% (3 runs) | 55.3 (3 runs) | 0.65x | 0.99x |
| java_threads_1k_platform | ms | lower | 58.2 ±18% (3 runs) | 49.7 (3 runs) | 82.6 (3 runs) | 64.4 (3 runs) | 1.42x | 1.30x |
| java_files_2k | ms | lower | 74.1 (3 runs) | 44.4 (3 runs) | 66.6 ±35% (3 runs) | 39.5 (3 runs) | 0.90x | 0.89x |
| java_http | req/s | higher | 4,427 (3 runs) | 10,652 (3 runs) | 4,608 (3 runs) | 10,725 (3 runs) | 0.96x | 0.99x |

### python

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| python_startup | ms | lower | 4.85 (3 runs) | 5.18 (3 runs) | 4.49 (3 runs) | 4.57 (3 runs) | 0.93x | 0.88x |
| python_fib30 | ms | lower | 61.5 (3 runs) | 61.7 (3 runs) | 60.9 (3 runs) | 61 (3 runs) | 0.99x | 0.99x |
| python_json | ms | lower | 65.9 (3 runs) | 66 (3 runs) | 66.2 (3 runs) | 66.7 (3 runs) | 1.00x | 1.01x |
| python_regex | ms | lower | 42.7 (3 runs) | 43.1 (3 runs) | 43.6 ±14% (3 runs) | 43.5 (3 runs) | 1.02x | 1.01x |
| python_numpy_matmul | ms | lower | 194 (3 runs) | 194 (3 runs) | 194 (3 runs) | 196 (3 runs) | 1.00x | 1.01x |
| python_sqlite_300_commits | ms | lower | 12.6 (3 runs) | 12.7 (3 runs) | 108 (3 runs) | 116 (3 runs) | 8.54x | 9.13x |
| python_sqlite_scan | ms | lower | 62.7 (3 runs) | 62.1 (3 runs) | 57 (3 runs) | 56.8 (3 runs) | 0.91x | 0.91x |
| python_multiprocessing | ms | lower | 103 (3 runs) | 38.2 (3 runs) | 78.9 (3 runs) | 29.7 (3 runs) | 0.77x | 0.78x |
| python_http | req/s | higher | 25,924 (3 runs) | 22,026 ±12% (3 runs) | 12,565 (3 runs) | 14,703 (3 runs) | 2.06x | 1.50x |

### node

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| node_startup | ms | lower | 39.3 (3 runs) | 39.5 (3 runs) | 39.8 (3 runs) | 40 (3 runs) | 1.01x | 1.01x |
| node_fib35 | ms | lower | 52.6 (3 runs) | 52.1 (3 runs) | 57 (3 runs) | 57.5 (3 runs) | 1.08x | 1.10x |
| node_json | ms | lower | 85.1 ±20% (3 runs) | 90.4 (3 runs) | 119 ±11% (3 runs) | 80.2 (3 runs) | 1.40x | 0.89x |
| node_gzip_20MB | ms | lower | 31.8 (3 runs) | 31.9 (3 runs) | 32.9 ±22% (3 runs) | 31.7 (3 runs) | 1.03x | 0.99x |
| node_files_2k | ms | lower | 55.8 (3 runs) | 51.3 (3 runs) | 32.1 (3 runs) | 31.6 (3 runs) | 0.57x | 0.62x |
| node_http | req/s | higher | 24,991 (3 runs) | 35,680 (3 runs) | 27,010 (3 runs) | 42,160 (3 runs) | 0.93x | 0.85x |

### redis

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| redis_set | req/s | higher | 91,533 (3 runs) | 125,392 (3 runs) | 253,165 (3 runs) | 366,972 (3 runs) | 0.36x | 0.34x |
| redis_get | req/s | higher | 90,703 (3 runs) | 125,786 (3 runs) | 198,020 (3 runs) | 366,972 (3 runs) | 0.46x | 0.34x |
| redis_set_pipelined | req/s | higher | 1,126,761 (3 runs) | 1,895,735 (3 runs) | 1,904,762 (3 runs) | 3,125,000 (3 runs) | 0.59x | 0.61x |
| redis_get_pipelined | req/s | higher | 1,186,944 (3 runs) | 1,895,735 (3 runs) | 2,040,816 (3 runs) | 3,571,428 (3 runs) | 0.58x | 0.53x |

### postgres

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| postgres_initdb | ms | lower | 254 (3 runs) | 241 (3 runs) | 255 (3 runs) | 259 (3 runs) | 1.00x | 1.07x |
| postgres_load | ms | lower | 239 (3 runs) | 195 (3 runs) | 250 (3 runs) | 236 (3 runs) | 1.05x | 1.21x |
| postgres_select | tx/s | higher | 44,867 (3 runs) | 137,318 (3 runs) | 63,060 (3 runs) | 79,263 (3 runs) | 0.71x | 1.73x |
| postgres_tpcb | tx/s | higher | 7,053 (3 runs) | 19,508 (3 runs) | 7,075 (3 runs) | 9,369 (3 runs) | 1.00x | 2.08x |

### build

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| build_make_j4 | ms | lower | 6,935 (3 runs) | 1,858 (3 runs) | 7,302 (3 runs) | 1,870 (3 runs) | 1.05x | 1.01x |
| build_git_commit | ms | lower | 96.8 (3 runs) | 104 (3 runs) | 81.9 (3 runs) | 83.9 (3 runs) | 0.85x | 0.81x |
| build_git_status | ms | lower | 3.39 (3 runs) | 2.16 (3 runs) | 1.12 (3 runs) | 1.05 (3 runs) | 0.33x | 0.49x |
| build_tar_gzip | ms | lower | 223 (3 runs) | 194 (3 runs) | 178 (3 runs) | 165 (3 runs) | 0.80x | 0.85x |

### netmac

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| net_mac_from_server | Gbit/s | higher | 2.12 (3 runs) | 1.98 (3 runs) | 24.3 (3 runs) | 25.3 (3 runs) | 0.09x | 0.08x |
| net_mac_to_server | Gbit/s | higher | 5.32 (3 runs) | 5.69 (3 runs) | 53.4 (3 runs) | 44.9 (3 runs) | 0.10x | 0.13x |
| net_mac_round_trip | us | lower | 49.6 (3 runs) | 35.5 (3 runs) | 72.7 (3 runs) | 74.6 (3 runs) | 1.47x | 2.10x |
| net_mac_new_connection | us | lower | 141 (3 runs) | 150 (3 runs) | 235 (3 runs) | 241 (3 runs) | 1.66x | 1.61x |

### webmac

| Figure | Unit | Better | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs | linoxs speed vs Apple, 1 CPU | linoxs speed vs Apple, 4 CPUs |
|---|---|---|---:|---:|---:|---:|---:|---:|
| web_mac_1k | req/s | higher | 38,151 (3 runs) | 79,860 ±10% (3 runs) | 41,867 (3 runs) | 51,937 (3 runs) | 0.91x | 1.54x |
| web_mac_1k_new_conn | req/s | higher | 8,270 (3 runs) | 8,801 (3 runs) | 14,885 (3 runs) | 14,739 (3 runs) | 0.56x | 0.60x |

### Failures

