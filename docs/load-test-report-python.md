# Báo cáo Kiểm thử Chịu tải (Load Test L1–L5)

| ID | Kịch bản | Concurrency | Requests | Errors (%) | Elapsed (s) | Req/s | Avg (ms) | p50 (ms) | p95 (ms) | p99 (ms) | Max (ms) | Kết quả |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| L1-10 | PING throughput (10 clients x 50) | 10 | 500 | 0 (0.00%) | 0.022 | 22972.0 | 0.43 | 0.36 | 0.82 | 1.98 | 2.24 | PASS |
| L1-50 | PING throughput (50 clients x 50) | 50 | 2500 | 0 (0.00%) | 0.068 | 37033.0 | 1.34 | 1.23 | 2.08 | 2.84 | 2.94 | PASS |
| L1-100 | PING throughput (100 clients x 50) | 100 | 5000 | 0 (0.00%) | 0.176 | 28340.1 | 3.51 | 3.42 | 4.87 | 5.38 | 5.49 | PASS |
| L2 | Capacity storm (100 active + 20 excess + reuse) | 120 | 120 | 0 (0.00%) | 0.064 | 1863.8 | 1.63 | 1.79 | 2.30 | 2.36 | 2.42 | PASS |
| L3 | Concurrent REGISTER+LOGIN PBKDF2-600k (10 clients) | 10 | 20 | 0 (0.00%) | 1.406 | 14.2 | 599.25 | 378.67 | 1071.38 | 1071.38 | 1071.38 | PASS |
| L4 | Lobby JOIN & broadcast storm (100 players) | 100 | 100 | 0 (0.00%) | 0.022 | 4607.8 | 10.30 | 1.22 | 20.93 | 20.93 | 20.93 | PASS |
| L5 | Gameplay START + QUALIFY ANSWER burst (100 players) | 100 | 100 | 0 (0.00%) | 0.060 | 1671.9 | 0.89 | 0.90 | 1.04 | 1.22 | 1.23 | PASS |

## Ghi chú chi tiết
- **L2**: accepted=100/100, rejected=20/20, reused=20/20
- **L3**: Real 600k-iteration PBKDF2-HMAC-SHA256 on single-threaded poll server
- **L4**: alive=100/100, lines_delivered=12516
- **L5**: MAIN=1, SUB=99, TURN_Q=100/100
