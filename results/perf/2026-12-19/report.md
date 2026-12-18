299 test runs; load average before each: median 2.2, highest 5.8

### start

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| start_true | ms | lower | 424 | 605 | 610 | 45 | 1.43x |

### micro

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| control_compute | ms | lower | 422 | 417 | 410 | 417 | 0.99x |
| first_touch_256MiB | ms | lower | 126 | 47.8 | 48.4 | 191 | 0.38x |
| control_memcpy | GB/s | higher | 56.2 | 56.4 | 55.9 | 56.5 | 1.00x |
| syscall_getppid | ns | lower | 754 | 70.9 | 70.4 | 4,871 | 0.09x |
| clock_gettime | ns | lower | 786 | 11.5 | 11.6 | 4.43 | 0.01x |
| read_64KiB_dev_zero | us | lower | 19.4 | 2.32 | 2.32 | 198 | 0.12x |
| mmap_touch_munmap | us | lower | 8.6 | 1.15 | 1.18 ±10% | 65 | 0.13x |
| thread_ping_pong | us | lower | 5.18 | 19.9 | 20.2 | 8.64 | 3.85x |
| fork_wait | us | lower | 160 | 67.3 | 67.8 | 853 | 0.42x |
| fork_exec_wait | us | lower | 378 | 162 | 165 | 3,031 | 0.43x |
| pipe_ping_pong | us | lower | 3.78 | 6.79 ±86% | 19.7 | 9.41 | 1.79x |

### disk_image

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| rootfs_write | MB/s | higher | 3,253 | 3,877 | 3,814 | 503 | 0.84x |
| rootfs_read | MB/s | higher | 3,896 | 33,742 | 33,441 | 334 | 0.12x |
| rootfs_random_read_4k | op/s | higher | 490,378 | 1,696,200 | 1,662,710 | 31,487 | 0.29x |
| rootfs_write_4k_fsync | op/s | higher | 324,799 | 14,779 | 14,168 | 18,867 | 21.98x |
| rootfs_create_small | files/s | higher | 99,780 | 103,458 | 103,833 | 13,796 | 0.96x |
| rootfs_stat | op/s | higher | 814,066 | 4,568,140 | 4,573,460 | 36,165 | 0.18x |
| rootfs_read_small | files/s | higher | 266,650 | 1,295,220 | 1,329,100 | 21,519 | 0.21x |
| rootfs_delete_small | files/s | higher | 443,220 | 740,116 | 731,009 | 20,398 | 0.60x |

### disk_mac

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| mac_dir_write | MB/s | higher | 1,820 | 2,226 ±16% | 2,253 | 503 | 0.82x |
| mac_dir_read | MB/s | higher | 3,948 | 33,756 | 33,678 | 335 | 0.12x |
| mac_dir_random_read_4k | op/s | higher | 458,311 | 1,725,630 | 1,720,310 | 33,591 | 0.27x |
| mac_dir_write_4k_fsync | op/s | higher | 33,945 ±17% | 10,747 ±23% | 11,585 ±11% | 19,286 | 3.16x |
| mac_dir_create_small | files/s | higher | 14,869 | 4,602 | 4,532 | 4,297 | 3.23x |
| mac_dir_stat | op/s | higher | 180,925 | 120,128 | 120,030 | 7,744 | 1.51x |
| mac_dir_read_small | files/s | higher | 29,850 | 7,737 | 7,806 | 12,159 | 3.86x |
| mac_dir_delete_small | files/s | higher | 19,266 | 10,513 | 10,370 | 6,750 | 1.83x |

### tree

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| image_read_first | ms | lower | 748 | 336 | 314 | – | 0.45x |
| image_read_again | ms | lower | 472 | 122 | 97.5 | – | 0.26x |

### netloop

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| net_loop_from_server | Gbit/s | higher | 14.5 | 68.9 | 138 ±17% | 9.16 | 0.21x |
| net_loop_to_server | Gbit/s | higher | 14.8 | 72.5 | 126 ±12% | 9.06 | 0.20x |
| net_loop_round_trip | us | lower | 6.05 | 23.6 | 23.5 | 90.2 | 3.91x |
| net_loop_new_connection | us | lower | 57.4 | 38.3 | 62.8 | 375 | 0.67x |

### nginx

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| nginx_1k | req/s | higher | 48,717 | 159,083 | 350,820 | – | 0.31x |
| nginx_1k_new_conn | req/s | higher | 26,500 | 58,726 | 79,685 | – | 0.45x |
| nginx_1m | req/s | higher | 1,899 | 9,479 | 13,130 | – | 0.20x |

### apache

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| apache_1k | req/s | higher | 26,686 | 62,592 | 159,369 | – | 0.43x |
| apache_1k_new_conn | req/s | higher | 12,101 | 28,802 | 82,397 | – | 0.42x |

### java

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| java_startup | ms | lower | 24.2 | 16.6 | 16.2 | – | 0.69x |
| java_javac | ms | lower | 658 | 513 | 273 | – | 0.78x |
| java_matrix | ms | lower | 229 | 228 | 229 | – | 1.00x |
| java_gc_churn | ms | lower | 1,000 | 846 | 248 | – | 0.85x |
| java_sort_parallel | ms | lower | 387 | 547 | 424 ±10% | – | 1.41x |
| java_threads_10k_virtual | ms | lower | 195 ±18% | 98.7 ±12% | 56.4 ±10% | – | 0.51x |
| java_threads_1k_platform | ms | lower | 116 ±11% | 39 ±54% | 63 | – | 0.34x |
| java_files_2k | ms | lower | 104 ±16% | 62.2 ±32% | 38 | – | 0.60x |
| java_http | req/s | higher | 4,265 | 4,902 | 11,719 | – | 0.87x |

### python

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| python_startup | ms | lower | 5.98 | 4.47 | 4.54 | 18.7 | 0.75x |
| python_fib30 | ms | lower | 60.8 | 60.9 | 60.8 | 61.1 | 1.00x |
| python_json | ms | lower | 77.8 | 64.6 | 64.8 | 91.5 | 0.83x |
| python_regex | ms | lower | 46.8 | 43.3 | 43.4 | 50.9 | 0.93x |
| python_numpy_matmul | ms | lower | 195 | 193 | 193 | 198 | 0.99x |
| python_sqlite_300_commits | ms | lower | 16.4 | 107 | 114 | 235 | 6.52x |
| python_sqlite_scan | ms | lower | 67.2 | 57.2 | 57.4 | 120 | 0.85x |
| python_multiprocessing | ms | lower | 107 | 82.7 ±29% | 30.1 | – | 0.77x |
| python_http | req/s | higher | 22,928 | 13,343 ±16% | 14,837 | 6,312 | 1.72x |

### node

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| node_startup | ms | lower | 46.2 | 38.7 | 38.7 | 102 | 0.84x |
| node_fib35 | ms | lower | 56 | 58.8 | 56.4 | 54.1 | 1.05x |
| node_json | ms | lower | 94.2 ±12% | 129 | 77.8 | 157 | 1.37x |
| node_gzip_20MB | ms | lower | 37.1 | 34.6 | 31.2 | 40.9 | 0.93x |
| node_files_2k | ms | lower | 68 | 30.8 | 30.7 | 512 | 0.45x |
| node_http | req/s | higher | 23,269 | 26,922 | 42,677 | – | 0.86x |

### redis

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| redis_set | req/s | higher | 62,402 | 251,572 ±12% | 373,832 | – | 0.25x |
| redis_get | req/s | higher | 59,701 | 204,082 ±15% | 377,358 | – | 0.29x |
| redis_set_pipelined | req/s | higher | 368,324 | 1,904,762 | 3,149,606 | – | 0.19x |
| redis_get_pipelined | req/s | higher | 377,715 | 2,051,282 | 3,636,364 | – | 0.18x |

### postgres

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| postgres_initdb | ms | lower | 295 | 247 | 250 | – | 0.84x |
| postgres_load | ms | lower | 346 | 253 | 231 | – | 0.73x |
| postgres_select | tx/s | higher | 41,433 | 64,018 | 70,548 | – | 0.65x |
| postgres_tpcb | tx/s | higher | 6,938 | 7,126 | 9,585 | – | 0.97x |

### build

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| build_make_j4 | ms | lower | 7,317 | 7,380 | 1,812 | – | 1.01x |
| build_git_commit | ms | lower | 163 | 80.8 | 81.3 | – | 0.50x |
| build_git_status | us | lower | 4,382 | 1,064 | 980 | – | 0.24x |
| build_tar_gzip | ms | lower | 230 | 181 | 164 | – | 0.79x |

### netmac

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| net_mac_from_server | Gbit/s | higher | 1.83 | 22.6 ±10% | 24.7 | 3.92 | 0.08x |
| net_mac_to_server | Gbit/s | higher | 4.62 | 52.9 ±13% | 45 ±10% | 2.76 | 0.09x |
| net_mac_round_trip | us | lower | 52.9 | 75 | 76.3 | 38.2 | 1.42x |
| net_mac_new_connection | us | lower | 168 | 247 | 258 | 294 | 1.47x |

### webmac

| Figure | Unit | Better | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick | linoxs speed vs Apple, 1 CPU |
|---|---|---|---:|---:|---:|---:|---:|
| web_mac_1k | req/s | higher | 33,686 | 38,600 ±12% | 52,195 ±12% | – | 0.87x |
| web_mac_1k_new_conn | req/s | higher | 7,463 | 14,892 | 14,649 | – | 0.50x |

### Failures

- carrick / disk_image: 5 failed (rounds 1, 2, 3, 4, 5; 8 figures before failing): `'00340 saved_esr=0x56000000 saved_far=0x60000cfd00 loaded_task=0x1 loaded_generation=0x2 loaded_mm=0x4 loaded_birth=0x7 reason=EntryBinding at=878:9 record=none\n'`
- carrick / tree: 5 failed (rounds 1, 2, 3, 4, 5; 1 figures before failing): `'   7 Segmentation fault      tar -cf - /usr/lib/python3* /usr/lib/git-core /usr/include /usr/share/nodejs /usr/lib/jvm\n         8                       | wc -c\n'`
- carrick / nginx: 2 failed (rounds 1, 2; 0 figures before failing): `'\nunable to connect to 127.0.0.1:9000 Connection refused\nunable to connect to 127.0.0.1:9000 Connection refused\n/t/nginx.sh: line 7: kill: (3) - No such process\n'`
- carrick / apache: 2 failed (rounds 1, 2; 0 figures before failing): `'exit 1: /t/sh.inc: line 5: 9: Bad file descriptor\nunable to connect to 127.0.0.1:9001 Connection refused\nunable to connect to 127.0.0.1:9001 Connection refused\n'`
- carrick / java: 2 failed (rounds 1, 2; 0 figures before failing): `'exit 1: /t/sh.inc: line 5: 9: Bad file descriptor\njava_startup failed: \njava_javac failed: \n'`
- carrick / python: 5 failed (rounds 1, 2, 3, 4, 5; 8 figures before failing): `'exit 1: multiprocessing failed: [Errno 38] Function not implemented\n'`
- carrick / node: 5 failed (rounds 1, 2, 3, 4, 5; 5 figures before failing): `'timeout after 60 s'`
- carrick / redis: 2 failed (rounds 1, 2; 0 figures before failing): `'timeout after 60 s'`
- carrick / postgres: 2 failed (rounds 1, 2; 0 figures before failing): `' code 1\ninitdb: removing data directory "/var/pg/d"\nFATAL:  signalfd() failed\nchild process exited with exit code 1\ninitdb: removing data directory "/var/pg/d"\n'`
- carrick / build: 2 failed (rounds 1, 2; 0 figures before failing): `'timeout after 60 s'`
- carrick / webmac: 2 failed (rounds 1, 2; 0 figures before failing): `'00340 saved_esr=0x56000000 saved_far=0x600096fd00 loaded_task=0x1 loaded_generation=0x2 loaded_mm=0x2 loaded_birth=0x4 reason=EntryBinding at=878:9 record=none\n'`
