# Báo cáo kiểm thử chịu tải

Báo cáo ghi lại kết quả chạy công cụ `build/loadtest` (mã nguồn trong
`tests/load/`) với server `build/server` ở chế độ một tiến trình, một luồng,
vòng lặp `poll()`. Mục tiêu là xác nhận server phục vụ ổn định 100 kết nối
đồng thời, giới hạn thiết kế theo luật R1, qua đủ năm kịch bản L1–L5 trong
kế hoạch dự án, đồng thời đo độ trễ phản hồi dưới tải.

## Công cụ và cách chạy lại

Công cụ viết bằng C11 với pthread. Mỗi luồng mô phỏng một client TCP, thời
gian đo bằng đồng hồ monotonic. Cờ `-m` chọn kịch bản:

| Chế độ | Kịch bản | Nội dung |
| --- | --- | --- |
| `ping` | L1a | Đăng nhập, đồng bộ qua barrier rồi gửi N lệnh PING liên tiếp |
| `join` | L1b | 100 client cùng REGISTER, LOGIN, sau đó cùng JOIN một lúc |
| `overflow` | L2 | Mở 150 kết nối, đếm số được phục vụ và số bị đóng |
| `game` | L3 | 100 người chơi trọn một ván, đo broadcast QUESTION |
| `churn` | L4 | 5.000 lần kết nối/ngắt, xen kẽ ngắt sạch và ngắt giữa dòng |
| `bad` | L5 | 10 loại dữ liệu xấu, mỗi loại lặp 100 vòng |

Toàn bộ năm kịch bản chạy bằng một lệnh, dùng server riêng và thư mục dữ
liệu tạm:

```bash
make loadtest-suite          # tương đương: sh tests/load/run_suite.sh build
```

Hoặc chạy từng kịch bản với server đang chạy (`-P` là PID của server để đọc
số file descriptor và VmRSS trong `/proc`):

```bash
./build/server -p 5600 -d data &
./build/loadtest -m join -p 5600 -c 100 -u join
./build/loadtest -m overflow -p 5600 -c 150 -P $!
./build/loadtest -m churn -p 5600 -n 5000 -P $!
./build/loadtest -m bad -p 5600 -n 100 -P $!
./build/loadtest -m game -p 5600 -c 100 -q data/questions.txt -u game
```

Kịch bản L3 dùng ngân hàng 5 câu (5 dòng đầu `data/questions.txt`) để ván
kết thúc trong khoảng 2 phút. Mỗi người chơi trả lời ngay khi nhận câu
hỏi, đúng với xác suất 70% (`-r`). `make test` chạy bản rút gọn
`run_suite.sh --quick` gồm L2, L4 và L5 để bắt lỗi hồi quy trong CI.

## Môi trường đo

Ubuntu 24.04.5, GCC 13.3, Intel Xeon 2,30 GHz (2 vCPU), 8 GB RAM. Server
và công cụ chạy cùng máy qua loopback, build mặc định của Makefile (`-g`,
không tối ưu), đo ngày 15/12/2026. Số liệu tuyệt đối sẽ khác trên máy khác;
điều cần giữ là không có lỗi và độ trễ ở mức mili giây.

## Kết quả

### L1a – Thông lượng PING

| Client | Request/client | Tổng request | Lỗi | Throughput (req/s) | p50 (ms) | p95 (ms) | p99 (ms) | max (ms) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 10 | 1000 | 10.000 | 0 | 110.780 | 0,065 | 0,149 | 0,221 | 1,204 |
| 100 | 50 | 5.000 | 0 | 128.032 | 0,599 | 1,044 | 1,757 | 5,790 |
| 100 | 200 | 20.000 | 0 | 143.911 | 0,606 | 0,929 | 2,073 | 15,290 |
| 100 | 1000 (ngâm tải) | 100.000 | 0 | 138.829 | 0,697 | 0,923 | 1,320 | 4,035 |

### L1b – 100 client cùng REGISTER, LOGIN, JOIN

| Lệnh | Thành công | p50 (ms) | p95 (ms) | max (ms) |
| --- | --- | --- | --- | --- |
| REGISTER | 100/100 | 15.257 | 19.515 | 24.715 |
| LOGIN | 100/100 | 15.513 | 15.593 | 15.593 |
| JOIN | 100/100 | 3,473 | 4,191 | 4,579 |

### L2 – Quá tải 150 kết nối

| Kết nối thử | Được phục vụ | Bị đóng | Phục vụ lại sau quá tải | Server sống | fd server trước / đầy / sau |
| --- | --- | --- | --- | --- | --- |
| 150 | 100 | 50 | 100/100 | Có | 5 / 105 / 5 |

### L3 – Một ván đầy đủ 100 người chơi

| Chỉ số | Giá trị |
| --- | --- |
| Người chơi nhận GAME_OVER | 100/100 |
| Client có cùng kết quả và cùng bảng điểm cuối | 100/100 |
| Số lần broadcast QUESTION | 5 |
| START → QUESTION đầu tiên (p50 / p95 / max) | 1,915 / 3,460 / 3,943 ms |
| Độ lệch lớn nhất giữa client nhận sớm nhất và muộn nhất | 3,044 ms |
| Đáp án đã gửi / người bị loại | 352 / 76 |
| Phản hồi lỗi ngoài dự kiến | 0 |
| Thời lượng ván | 120,0 s (4 lượt × 30 s) |

### L4 – 5.000 lần kết nối/ngắt

| Chu kỳ | Ngắt sạch (PING/PONG) | Ngắt giữa dòng | Lỗi | Tốc độ | fd server (đầu → mỗi 1.000 → cuối) | VmRSS server |
| --- | --- | --- | --- | --- | --- | --- |
| 5.000 | 2.500 | 2.500 | 0 | 34.910 kết nối/s | 5 → 5 → 5 | 12.364 kB, không đổi |

### L5 – Dữ liệu xấu, 100 vòng mỗi loại

| Trường hợp | Kỳ vọng | Đạt |
| --- | --- | --- |
| Dòng 2.000 byte không hợp lệ | `400`, kết nối vẫn PING được | 100/100 |
| Lệnh lạ `HELLO\|world` | `400` | 100/100 |
| Trường rỗng `LOGIN\|\|` | `400` | 100/100 |
| Byte NUL giữa dòng | `400`, kết nối vẫn dùng được | 100/100 |
| `ANSWER` khi chưa đăng nhập | `401` | 100/100 |
| Dòng kết thúc CRLF | `PONG` | 100/100 |
| Gửi `PING\n` từng byte | `PONG` | 100/100 |
| 5 lệnh PING trong một lần gửi | 5 dòng `PONG` | 100/100 |
| 512 byte nhị phân ngẫu nhiên | `400` | 100/100 |
| Đóng kết nối giữa dòng `REGISTER\|...` | Server không crash | 100/100 |

Sau L5, số fd của server giữ nguyên 5 và một kết nối mới vẫn nhận `PONG`.
Chạy server dưới `valgrind --leak-check=full` qua L2, L4, L5 và L1b thu nhỏ
cho kết quả 0 lỗi bộ nhớ, không rò rỉ, server thoát mã 0 khi nhận SIGTERM.

## Lỗi phát hiện và đã sửa

1. **Client bị ngắt khi nhiều người JOIN cùng lúc.** Lần chạy L1b đầu tiên
   chỉ 50–56/100 client JOIN thành công. Mỗi JOIN broadcast PLAYERS tới
   mọi người trong phòng; khi 100 JOIN được xử lý trong cùng một vòng
   `poll()`, bộ đệm ghi 16 KB của những người vào sớm bị đầy trước khi kịp
   gửi và server đóng kết nối của họ. Bản sửa trong `src/server/net.c` đẩy
   dữ liệu đang chờ xuống socket không chặn (`flush_pending`) khi bộ đệm
   sắp đầy và dùng bộ đệm 128 KB. Client thật sự không đọc vẫn bị ngắt
   để bảo vệ bộ nhớ server. Sau khi sửa: 100/100.
2. **Một số client nhận câu hỏi trễ khoảng 40 ms.** L3 ban đầu cho độ lệch
   41,3 ms giữa các client, trong khi phần lớn nhận dưới 3 ms. Nguyên nhân
   là thuật toán Nagle giữ gói nhỏ chờ ACK trễ của client. Vì người trả lời
   đúng nhanh nhất trở thành MAIN, độ trễ này ảnh hưởng tính công bằng.
   Server bật `TCP_NODELAY` cho mọi kết nối được chấp nhận; độ lệch giảm
   còn 3,0 ms với 100 người (0,4 ms với 30 người, so với 42 ms trước đó).

## Phân tích

Với 100 client đồng thời, PING có p99 khoảng 1–2 ms và thông lượng trên
100.000 request/s, phù hợp với mô hình một luồng: mỗi request chỉ tốn một
lần đọc, định tuyến và ghi bộ đệm, không có khoá. Các giá trị max 5–15 ms
xuất hiện đơn lẻ khi hệ điều hành lập lịch lại luồng trên máy 2 vCPU.

Điểm nghẽn rõ nhất là đăng ký và đăng nhập. Mỗi REGISTER hoặc LOGIN chạy
PBKDF2-HMAC-SHA256 600.000 vòng, khoảng 150 ms, ngay trong vòng lặp sự
kiện. 100 người đăng nhập cùng lúc làm server bận khoảng 15 giây cho mỗi
đợt, nên tiêu chí "p95 < 100 ms" của L1 chỉ đạt với JOIN (p95 4,2 ms),
không đạt với REGISTER/LOGIN. Trong thời gian này các client khác cũng
phải chờ. Nhóm giữ số vòng lặp vì an toàn mật khẩu và vì đăng nhập chỉ xảy
ra một lần mỗi phiên, thường trước khi ván bắt đầu. Hướng cải thiện nếu
cần: chuyển việc băm mật khẩu sang luồng phụ hoặc giảm số vòng lặp qua cấu
hình build.

Kịch bản L2 cho thấy kết nối thứ 101 trở đi bị đóng ngay ở tầng kết nối,
không làm gián đoạn 100 kết nối đang mở; phòng chờ cũng giới hạn 100
người nên không client nào đi tới bước JOIN để nhận `503|ROOM_FULL`. L4 và
L5 không làm tăng số fd hay bộ nhớ, server không crash và luôn trả mã lỗi
đúng giao thức.

## Kết luận

Server đạt yêu cầu chịu tải của đề: phục vụ ổn định 100 client đồng thời,
từ chối đúng phần vượt giới hạn, chơi trọn một ván 100 người với mọi client
nhận cùng kết quả, không rò rỉ fd hay bộ nhớ qua 5.000 lần kết nối và chịu
được dữ liệu xấu. Hai lỗi phát hiện trong quá trình đo đã được sửa và có
số liệu trước/sau. Giới hạn còn lại là chi phí PBKDF2 khi nhiều người đăng
nhập cùng lúc, đã được ghi nhận như một đánh đổi có chủ đích.

## Bộ kiểm thử bổ sung bằng Python

Ngoài công cụ C ở trên, nhóm có thêm `tests/load/load_test.py` (asyncio)
đo PING với 10/50/100 client, bão kết nối 120 kết nối, REGISTER/LOGIN
đồng thời, JOIN của 100 người và vòng loại với 100 người. Chạy bằng
`make load-test`; kết quả ghi vào `docs/load-test-report-python.md`.
