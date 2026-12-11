# Báo cáo kiểm thử chịu tải

Báo cáo ghi lại kết quả chạy công cụ `tests/load/loadtest.c` với server
`build/server` ở chế độ một tiến trình, một luồng, vòng lặp `poll()`.
Mục tiêu là xác nhận server phục vụ ổn định 100 kết nối đồng thời — giới
hạn thiết kế theo luật R1 — và đo độ trễ phản hồi dưới tải.

## Công cụ và cách chạy lại

Công cụ load test viết bằng C11 với pthread. Mỗi luồng mô phỏng một
client: kết nối TCP, REGISTER (chấp nhận 409 nếu tài khoản đã có), LOGIN,
đồng bộ qua barrier để mọi client cùng bắt đầu, rồi gửi N lệnh PING liên
tiếp và đo thời gian từ lúc gửi đến lúc nhận PONG bằng đồng hồ monotonic.
Kết thúc, các độ trễ được gộp lại để tính min, mean, p50, p95, p99 và max.
Throughput tính riêng trên pha PING vì pha đăng nhập bị chi phối bởi
PBKDF2 (chậm có chủ đích để chống dò mật khẩu).

```bash
make all loadtest
./build/server -p 5600 -d /tmp/loaddata &
./build/loadtest -p 5600 -c 100 -n 1000
```

Tham số: `-h` host (mặc định 127.0.0.1), `-p` port, `-c` số client đồng
thời (mặc định 100), `-n` số request mỗi client. Công cụ thoát mã 0 khi
không có lỗi kết nối hay sai lệch giao thức.

## Môi trường đo

Ubuntu 22.04, GCC 11.4, Intel Core i7-13700HX (2 vCPU cấp cho sandbox),
4 GB RAM. Server và công cụ load test chạy cùng máy qua loopback, ngày đo
11/12/2026. Số liệu tuyệt đối sẽ khác trên máy khác, điều cần giữ là
không có lỗi và độ trễ p99 ở mức mili giây.

## Kết quả

| Kịch bản | Client | Request/client | Tổng request | Lỗi | Throughput (req/s) | p50 (ms) | p95 (ms) | p99 (ms) | max (ms) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Tải nhẹ | 10 | 1000 | 10.000 | 0 | 240.117 | 0,034 | 0,055 | 0,100 | 1,736 |
| Tải chuẩn | 100 | 50 | 5.000 | 0 | 201.676 | 0,457 | 0,687 | 0,971 | 1,921 |
| Tải dày | 100 | 200 | 20.000 | 0 | 248.743 | 0,369 | 0,592 | 0,731 | 2,288 |
| Ngâm tải | 100 | 1000 | 100.000 | 0 | 272.515 | 0,340 | 0,547 | 0,718 | 5,482 |

Cả bốn kịch bản đều không có lỗi kết nối hay lỗi giao thức
(`connect_failures=0 protocol_failures=0`). Kịch bản ngâm tải xử lý
100.000 request trong 367 ms pha PING.

## Phân tích

Với 100 client đồng thời, độ trễ p99 dưới 1 ms và điểm max 5,5 ms xuất
hiện đơn lẻ, phù hợp với mô hình một luồng: mỗi request chỉ tốn một lần
đọc, định tuyến và ghi buffer, không có khóa. Độ trễ trung bình tăng từ
0,037 ms (10 client) lên khoảng 0,35–0,45 ms (100 client) do các dòng
phải xếp hàng qua một vòng `poll()`, đúng dự kiến thiết kế.

Pha đăng nhập chiếm phần lớn thời gian chạy (khoảng 10 giây cho 100
LOGIN, tức ~100 ms mỗi PBKDF2). Đây là chi phí cố ý một lần mỗi phiên,
không ảnh hưởng độ trễ trong ván. Nếu cần rút ngắn demo có thể giảm số
vòng lặp PBKDF2 bằng cấu hình build, nhóm quyết định giữ nguyên vì an
toàn mật khẩu quan trọng hơn tốc độ đăng nhập.

Giới hạn 100 kết nối và việc từ chối kết nối thứ 101, tái sử dụng chỗ
trống sau khi ngắt đã được kiểm chứng tự động trong
`tests/integration/test_capacity.py` thuộc `make test`.

## Kết luận

Server đạt yêu cầu chịu tải của đề: phục vụ ổn định 100 client đồng
thời, không rơi request, độ trễ p99 dưới 1 ms trên loopback và vẫn bền
qua kịch bản ngâm tải 100.000 request. Không phát hiện điểm nghẽn cần
tối ưu thêm ở mức tải mục tiêu.
