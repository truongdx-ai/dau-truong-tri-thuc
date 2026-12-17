# Báo cáo kiểm thử chịu tải

Báo cáo ghi lại kết quả chạy công cụ `build/loadtest` (mã nguồn trong
`tests/load/`) với server `build/server` theo mô hình đa luồng: mỗi client
một luồng, một luồng hẹn giờ, trạng thái chung bảo vệ bằng mutex (xem mục
"Mô hình đa luồng của server" trong README). Mục tiêu là xác nhận server phục vụ ổn định 100 kết nối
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
không tối ưu), đo ngày 17/12/2026 với server đa luồng. Số liệu tuyệt đối sẽ khác trên máy khác;
điều cần giữ là không có lỗi và độ trễ ở mức mili giây.

## Kết quả

### L1a – Thông lượng PING

| Client | Request/client | Tổng request | Lỗi | Throughput (req/s) | p50 (ms) | p95 (ms) | p99 (ms) | max (ms) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 10 | 1000 | 10.000 | 0 | 73.083 | 0,084 | 0,416 | 0,750 | 1,689 |
| 100 | 50 | 5.000 | 0 | 70.593 | 0,130 | 4,719 | 14,617 | 34,359 |
| 100 | 200 | 20.000 | 0 | 62.750 | 0,176 | 5,962 | 10,867 | 38,213 |
| 100 | 1000 (ngâm tải) | 100.000 | 0 | 72.549 | 0,655 | 4,974 | 9,413 | 44,083 |

### L1b – 100 client cùng REGISTER, LOGIN, JOIN

| Lệnh | Thành công | p50 (ms) | p95 (ms) | max (ms) |
| --- | --- | --- | --- | --- |
| REGISTER | 100/100 | 6.695 | 12.471 | 13.097 |
| LOGIN | 100/100 | 12.780 | 13.073 | 13.095 |
| JOIN | 100/100 | 4,279 | 12,638 | 14,707 |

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
| START → QUESTION đầu tiên (p50 / p95 / max) | 3,141 / 3,796 / 3,889 ms |
| Độ lệch lớn nhất giữa client nhận sớm nhất và muộn nhất | 1,527 ms |
| Đáp án đã gửi / người bị loại | 352 / 76 |
| Phản hồi lỗi ngoài dự kiến | 0 |
| Thời lượng ván | 120,2 s (4 lượt × 30 s) |

### L4 – 5.000 lần kết nối/ngắt

| Chu kỳ | Ngắt sạch (PING/PONG) | Ngắt giữa dòng | Lỗi | Tốc độ | fd server (đầu → mỗi 1.000 → cuối) | VmRSS server |
| --- | --- | --- | --- | --- | --- | --- |
| 5.000 | 2.500 | 2.500 | 0 | 18.538 kết nối/s | 5 → 5 → 5 | 22.072 kB, không đổi |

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
Server cũng được build với ThreadSanitizer (`-fsanitize=thread`) và chạy qua
toàn bộ test tích hợp, L2/L4/L5 rút gọn, 25 người đăng ký và đăng nhập đồng
thời và một ván 10 người: không có cảnh báo data race hay deadlock, server
thoát mã 0 khi nhận SIGTERM.

## So sánh trước và sau khi chuyển sang đa luồng

Đo trên cùng máy: 99 client chạy L1b (REGISTER, LOGIN, JOIN đồng thời), cùng
lúc một client khác gửi PING mỗi 50 ms bằng `tests/load/ping_probe.py` để xem
người đang chơi bị ảnh hưởng thế nào.

| Chỉ số | Bản một luồng (`poll()`) | Bản đa luồng |
| --- | --- | --- |
| PING của người khác trong lúc 99 người đăng nhập: p50 / p95 | 0,23 / 0,40 ms | 0,11 / 1,20 ms |
| PING chậm nhất của người khác | **13.015 ms** | **52 ms** |
| Số PING đo được trong 30 giây | 93 (bị treo theo server) | 593 |
| Tổng thời gian 99 người đăng ký + đăng nhập | 25,4 s | 25,7 s |

Bản một luồng băm mật khẩu ngay trong vòng lặp sự kiện, nên trong lúc có
người đăng nhập, mọi client khác phải chờ (một PING mất 13 giây). Bản đa
luồng băm mật khẩu ngoài mutex trên luồng của chính người đăng nhập, nên
người đang chơi vẫn nhận phản hồi trong vài chục mili giây. Trên máy 2 lõi,
semaphore chỉ cho 1 luồng băm cùng lúc để chừa 1 lõi cho vào/ra, nên tổng
thời gian đăng nhập không đổi; máy nhiều lõi hơn sẽ băm song song và nhanh hơn.

Đổi lại, PING khi 100 client cùng gửi liên tục có p95 khoảng 5 ms thay vì
khoảng 1 ms, vì 100 luồng phải tranh nhau một mutex và hệ điều hành chuyển
qua lại giữa các luồng trên 2 lõi. Mức này vẫn rất nhỏ so với cửa sổ trả
lời 30 giây; độ lệch nhận câu hỏi giữa 100 người chơi còn 1,5 ms.

## Lỗi phát hiện và đã sửa (khi server còn chạy một luồng)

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

Với 100 client đồng thời, server đa luồng đạt khoảng 60.000–70.000 PING/s,
p50 dưới 1 ms và p99 khoảng 10–15 ms. Mỗi lệnh phải lấy một mutex chung nên
các lệnh vẫn chạy lần lượt; phần chạy song song thật sự là đọc socket, tách
dòng và băm mật khẩu. Giá trị max 30–45 ms xuất hiện đơn lẻ khi 100 luồng
tranh nhau 2 lõi CPU.

Đăng ký và đăng nhập vẫn là thao tác chậm nhất: mỗi lần chạy
PBKDF2-HMAC-SHA256 600.000 vòng, khoảng 130 ms. Khi 100 người đăng nhập
cùng lúc, người cuối phải chờ khoảng 13 giây trên máy 2 lõi, nên tiêu chí
"p95 < 100 ms" của L1 chỉ đạt với JOIN. Khác với bản một luồng, thời gian
chờ này chỉ ảnh hưởng người đang đăng nhập, không làm chậm người đang chơi.
Nhóm giữ số vòng lặp vì an toàn mật khẩu.

Kịch bản L2 cho thấy kết nối thứ 101 trở đi bị đóng ngay ở luồng chính,
không làm gián đoạn 100 kết nối đang mở. L4 và L5 không làm tăng số fd hay
bộ nhớ: luồng của client đã thoát được thu hồi (`pthread_join`) trước khi
chỗ trống được dùng lại. VmRSS khoảng 22 MB gồm bộ đệm ghi 128 KB cho mỗi
chỗ và ngăn xếp 256 KB của các luồng.

## Kết luận

Server đa luồng đạt yêu cầu chịu tải của đề: phục vụ ổn định 100 client
đồng thời, từ chối đúng phần vượt giới hạn, chơi trọn một ván 100 người với
mọi client nhận cùng kết quả, không rò rỉ fd hay bộ nhớ qua 5.000 lần kết
nối, chịu được dữ liệu xấu và không có data race theo ThreadSanitizer. So với
bản một luồng, người đang chơi không còn bị treo khi có người đăng nhập.

## Bộ kiểm thử bổ sung bằng Python

Ngoài công cụ C ở trên, nhóm có thêm `tests/load/load_test.py` (asyncio)
đo PING với 10/50/100 client, bão kết nối 120 kết nối, REGISTER/LOGIN
đồng thời, JOIN của 100 người và vòng loại với 100 người. Chạy bằng
`make load-test`; kết quả ghi vào `docs/load-test-report-python.md`.
