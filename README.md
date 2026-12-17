# Đấu trường tri thức

Dự án môn Lập trình mạng mô phỏng gameshow nhiều người chơi bằng C11 trên Linux.
Server TCP nhận kết nối IPv4 tại `127.0.0.1`, hỗ trợ đăng ký, đăng nhập,
phòng chờ, vòng loại và lượt chơi có tính điểm. Server xử lý nhiều client
bằng **đa luồng (POSIX threads)**: mỗi client một luồng. Client CLI vừa nhận
sự kiện từ server vừa đọc lệnh người dùng bằng `poll()`.

## Mô hình đa luồng của server

Mã nằm trong `src/server/net.c`. Server có ba loại luồng:

| Luồng | Số lượng | Việc làm |
| --- | --- | --- |
| Luồng chính | 1 | `accept()` kết nối mới, tạo luồng client, đóng ngay kết nối thứ 101 |
| Luồng client | 1 cho mỗi client, tối đa 100 | `recv()` socket của mình, tách dòng, xử lý lệnh, gửi trả lời |
| Luồng hẹn giờ | 1 | Kết thúc lượt khi hết 30/60 giây, đóng phiên quá 5 phút không hoạt động |

Trạng thái dùng chung (phiên, phòng chờ, ván chơi, bộ đệm ghi của các client)
được bảo vệ bởi một `pthread_mutex_t`. Mỗi lệnh chạy trọn vẹn khi giữ khoá,
nên thứ tự xử lý vẫn rõ ràng: người trả lời đúng trước là người được khoá
xử lý trước. Gửi tin cho người khác (broadcast câu hỏi, bảng điểm) chỉ ghi
vào bộ đệm của người nhận rồi đẩy xuống socket không chặn, nên một client
chậm không làm treo luồng khác.

Việc băm mật khẩu PBKDF2 (khoảng 150 ms mỗi lần) chạy **ngoài khoá**: dispatcher
nhả khoá trong lúc băm (`unlock`/`relock` trong `Dispatcher`), và một semaphore
giới hạn số luồng băm cùng lúc bằng số lõi CPU trừ một. Nhờ vậy khi nhiều người
đăng ký hoặc đăng nhập, những người đang chơi vẫn nhận phản hồi trong vài
mili giây thay vì phải chờ. Khi ghi `users.db`, mật khẩu được băm trước rồi
mới khoá file (`flock`), nên các luồng chỉ chờ nhau ở bước ghi file ngắn.

Các luồng phụ chặn mọi tín hiệu nên SIGINT/SIGTERM luôn đến luồng chính;
khi dừng, luồng chính đánh thức các luồng client bằng `shutdown()` và
`pthread_join()` tất cả trước khi thoát. Mã đã được kiểm tra với
ThreadSanitizer (`-fsanitize=thread`) qua test tích hợp, ván 10 người và 25
người đăng nhập đồng thời, không có cảnh báo data race.

## Build và kiểm thử trên Ubuntu hoặc WSL

```bash
sudo apt update
sudo apt install -y git build-essential gcovr valgrind clang-format libssl-dev python3
make all
make test
make coverage
make load-test
make valgrind
make format-check
```

Để thử server, chạy `./build/server -p 5500 -d data` trong một terminal WSL.
Trong terminal thứ hai, chạy `nc 127.0.0.1 5500`, nhập `PING` và nhấn Enter.
Server trả về `PONG`. Nhập `REGISTER|an|123` để thử đăng ký lần đầu.
Server trả về `200|OK`, lưu bản ghi vào `data/users.db` và ghi sự kiện vào
`data/server.log`. Gửi lại cùng tên nhận `409|USER_EXISTS`. Nhấn Ctrl+C
trong terminal của server để dừng.

Mật khẩu được lưu dưới dạng PBKDF2-HMAC-SHA256 với salt ngẫu nhiên riêng
cho từng tài khoản. Khi khởi động, server kiểm tra `data/questions.txt`.
Mỗi dòng có dạng `Câu hỏi|A|B|C|D|Đáp án đúng`, ví dụ
`2 + 2 bằng bao nhiêu?|1|2|3|4|D`. Dùng UTF-8 và kết thúc mỗi dòng bằng LF.

`make coverage` tạo báo cáo tại `coverage/index.html`. Gcovr đo số dòng
được chạy trong mã nguồn dự án, loại trừ các tệp `main.c` dành cho điểm vào
của server và client. Tỉ lệ hiện tại chỉ phản ánh phần mã đã có.
Unity v2.6.1 được lưu cùng giấy phép ở `third_party/unity/`.

## Demo Tuần 2 với hai client

Mở ba terminal WSL trong thư mục dự án. Terminal đầu chạy server:

```bash
./build/server -p 5500 -d data
```

Hai terminal còn lại đều chạy `./build/client -h 127.0.0.1 -p 5500`.
Client hiện menu lệnh. Ở client đầu nhập lần lượt:

```text
REGISTER|an|123
LOGIN|an|123
JOIN
```

Ở client thứ hai nhập:

```text
REGISTER|tu|456
LOGIN|tu|456
JOIN
```

Nếu tài khoản đã có, tiếp tục bằng LOGIN. Hai client đều nhận danh sách
PLAYERS. Client đầu là host vì JOIN trước. Nhập START ở client thứ hai
nhận 403 NOT_HOST. Nhập START ở host nhận 200 OK và câu hỏi vòng loại.

LEAVE rời phòng và giữ phiên đăng nhập. LOGOUT xoá phiên và rời phòng.
Mất kết nối hoặc không hoạt động trong 5 phút cũng xoá phiên. Client tự
gửi PING mỗi phút. Quyền host chuyển cho người còn lại có thời điểm JOIN
sớm nhất. Khi mọi người đã rời phòng, có thể JOIN để thử lại.

`make test` chạy cả Unity và kịch bản TCP tự động với hai tài khoản cùng
client thực. Các test sử dụng thư mục dữ liệu tạm.

Bộ test TCP còn kiểm tra giới hạn 100 kết nối, từ chối kết nối thứ 101,
duy trì phản hồi cho các kết nối đang mở và tái sử dụng chỗ trống sau khi
ngắt kết nối. Client được kiểm tra với đầu vào chứa NUL và lệnh cuối chưa
có LF. Log ghi nhận LOGOUT, đóng phiên và hết hạn phiên.

## Chơi một ván Tuần 3

Mở server và ba client, đăng nhập bằng ba tài khoản khác nhau rồi JOIN.
Người JOIN đầu tiên nhập START. Client hiển thị nội dung và bốn lựa chọn.
Nhập `ANSWER|qid|A` hoặc B, C, D theo qid vừa nhận. Mỗi người được gửi
một đáp án cho mỗi câu. MAIN được nhập `SKIP|qid` tối đa hai lần trong ván.

Vòng loại cho mọi người 30 giây. Người đúng nhanh nhất thành MAIN. Nếu
cùng mili giây, thứ tự server nhận dòng hoàn chỉnh quyết định. Không ai
đúng thì hỏi câu mới, tối đa ba lần. Lượt chính cho SUB 30 giây và MAIN
60 giây. Server đợi cửa sổ 30 giây đóng rồi mới tính điểm. MAIN chưa trả
lời được đợi đến 60 giây. Đáp án đến đúng mốc hết hạn bị từ chối.

Mỗi ván bắt đầu với 10 điểm. MAIN đúng nhận điểm của SUB sai. MAIN sai
bị loại, điểm MAIN chia cho SUB đúng, người đúng nhanh nhất thành MAIN.
SKIP chia phần nguyên một nửa điểm MAIN cùng điểm SUB sai cho SUB đúng.
Điểm dư chia cho người đúng nhanh nhất. Không SUB nào đúng khi SKIP thì
MAIN giữ điểm và thắng. MAIN sai mà không SUB nào đúng thì NO_WINNER.

Các cách hiểu này theo giả định ở mục 2 của kế hoạch và còn cần xác nhận
từ thầy. Chia đôi điểm lẻ thì MAIN giữ phần làm tròn lên. Hết câu hỏi,
người sống sót có điểm cao nhất thắng, bằng điểm chọn khe kết nối nhỏ
nhất. Ngân hàng câu hỏi được xáo khi server khởi động.

TURN_RESULT, ELIMINATED và GAME_OVER thông báo kết quả. Sau GAME_OVER
có thể START lại với điểm reset và qid mới. LEAVE, LOGOUT hoặc mất kết
nối trong lượt được xử lý như trả lời sai.

`make test` gồm đồng hồ giả cho 30/60 giây và kịch bản ba client qua
TCP chạy một lượt 30 giây thật, vì vậy test và coverage cần thêm thời gian.

## Bản hoàn thiện Tuần 4

Client hiển thị bảng điểm ở đầu ván, sau mỗi lượt và khi ván kết thúc.
Bảng điểm gồm tên, điểm và trạng thái ACTIVE, ELIMINATED hoặc DISCONNECTED.
MAIN bỏ qua nhận kết quả SKIPPED. Người hết thời gian nhận
ELIMINATED với lý do TIMEOUT.

Khi chạy trong terminal, client hiển thị đếm ngược trên stderr. Đồng hồ
bắt đầu khi nhận QUESTION, server quyết định thời điểm hết hạn. Khi chuyển
đầu ra sang file hoặc chạy test qua pipe, các dòng giao thức và kết quả vẫn
được giữ, countdown chỉ xuất hiện nếu stderr là terminal. Người chơi có thể
nhập tắt `A`, `B`, `C`, `D` (không phân biệt hoa thường) hoặc `SKIP` trong
lượt `TURN` để client tự ghép `qid`; vẫn hỗ trợ lệnh đầy đủ `ANSWER|qid|A`
và `SKIP|qid`. Thêm cờ `-r` (`./build/client -r -h 127.0.0.1 -p 5500`) nếu
chỉ muốn xem nguyên dòng giao thức gốc.

Log ghi nhận START, ANSWER, SKIP và các sự kiện QUESTION, ROLE,
TURN_RESULT, ELIMINATED, GAME_OVER. Tên người chơi và qid giúp đối chiếu
diễn biến, mật khẩu và nội dung câu hỏi không được ghi vào log game.

Các regression gồm MAIN mất kết nối sau SKIP, SKIP không có SUB đúng,
tính điểm dư cho 100 người và việc đăng nhập lại vào khe kết nối đã dùng.
Phiên đăng nhập lại không nhận kết quả của phiên cũ. Kịch bản TCP kiểm
tra điểm cuối cùng và bảng điểm của các client.

Tag `v0.9.0` đánh dấu mốc chức năng Tuần 4 sau khi CI đạt. Nhóm cần chạy demo với người
ngoài nhóm theo kế hoạch và review trước khi merge vào main.

## Kiểm thử chịu tải Tuần 5

`make loadtest` build công cụ `build/loadtest` viết bằng C11 với pthread
từ các tệp trong `tests/load/`. Mỗi luồng mô phỏng một client, đo thời gian
bằng đồng hồ monotonic. Cờ `-m` chọn kịch bản:

| Chế độ | Kịch bản | Kiểm tra |
| --- | --- | --- |
| `ping` | L1a – thông lượng | Đăng nhập rồi gửi PING liên tiếp, đo độ trễ p50/p95/p99 |
| `join` | L1b – đồng thời | Các client cùng REGISTER, LOGIN rồi cùng JOIN |
| `overflow` | L2 – quá tải | Mở hơn 100 kết nối, 100 được phục vụ, phần vượt bị đóng |
| `game` | L3 – ván đầy đủ | 100 người chơi trọn một ván, đo broadcast QUESTION |
| `churn` | L4 – kết nối liên tục | Kết nối và ngắt N lần, theo dõi số fd và RAM của server |
| `bad` | L5 – dữ liệu xấu | Dòng quá dài, lệnh rác, byte NUL, gửi từng byte, đóng giữa chừng |

```bash
make all loadtest
./build/server -p 5600 -d data &
./build/loadtest -m ping -p 5600 -c 100 -n 1000
./build/loadtest -m churn -p 5600 -n 5000 -P $!
```

Tham số chung: `-h` host, `-p` port, `-c` số client, `-n` số request
hoặc số vòng, `-P` PID của server để đọc số fd và VmRSS trong `/proc`,
`-u` tiền tố tên tài khoản. Chế độ `game` nhận thêm `-q` tệp câu hỏi để
biết đáp án đúng, `-r` tỉ lệ trả lời đúng (mặc định 70%) và `-t` thời
gian chờ tối đa. Công cụ in `status=PASS` và thoát mã 0 khi đạt.

`make loadtest-suite` chạy toàn bộ L1–L5 với server riêng và thư mục dữ
liệu tạm, mất khoảng 5 phút vì ván L3 có các lượt 30 giây thật. `make test`
chạy bản rút gọn (`tests/load/run_suite.sh --quick`) gồm L2, L4 và L5.
Số liệu đo và phân tích nằm trong `docs/load-test-report.md`.

Bộ unit test Tuần 5 bổ sung các nhánh lỗi của log, account, question và
client_net như stream không ghi được, đường dẫn cơ sở dữ liệu quá dài,
thư mục không tạo được file tạm, lựa chọn câu hỏi quá dài và kết nối bị
từ chối. Test quyền thư mục tự bỏ qua khi chạy bằng root vì root không bị
giới hạn quyền. Coverage toàn dự án đạt 94,4% dòng, trên ngưỡng 90% mà
CI yêu cầu.

Load test phát hiện và đã sửa hai lỗi trong `src/server/net.c`: người vào
phòng sớm bị ngắt kết nối khi 100 người JOIN cùng lúc làm đầy bộ đệm ghi,
và một số client nhận QUESTION trễ khoảng 40 ms do thuật toán Nagle. Server
nay đẩy dữ liệu xuống socket khi bộ đệm sắp đầy và bật `TCP_NODELAY`.

Ngân hàng câu hỏi `data/questions.txt` có 60 câu về mạng máy tính, lập
trình C, toán, khoa học, địa lý và văn hoá, đáp án đúng phân bố đều A–D.

## Bộ kiểm thử chịu tải bằng Python

Ngoài công cụ C ở trên, `tests/load/load_test.py` là bộ kiểm thử bổ sung bằng Python asyncio, sinh báo cáo tại `docs/load-test-report-python.md`:

```bash
make load-test
```

Kịch bản trong `tests/load/load_test.py` gồm 5 mức kiểm thử (L1–L5):

- **L1**: Đo thông lượng (`req/s`) và độ trễ (`avg`, `p50`, `p95`, `p99`, `max`) với `10`, `50`, `100` client gửi `PING` đồng thời.
- **L2**: Mở đồng thời `100` kết nối hợp lệ + `20` kết nối vượt ngưỡng, xác minh từ chối sạch và tái sử dụng khe kết nối.
- **L3**: Kiểm thử đồng thời `REGISTER` + `LOGIN` dùng PBKDF2-HMAC-SHA256 thật (600.000 vòng).
- **L4**: `100` người chơi đồng loạt `JOIN` kích hoạt phát sóng `PLAYERS` phân mảnh.
- **L5**: `100` người chơi cùng `START`, nhận `QUESTION` + `SCOREBOARD` ban đầu (100 dòng mỗi client) và đồng loạt gửi `ANSWER` vòng loại, xác minh đúng `1 MAIN` và `99 SUB`.

## Chơi bằng giao diện web

Ngoài client dòng lệnh, có thể chơi trên trình duyệt:

```bash
make web            # bật server game (cổng 5500) và cổng web (cổng 8080)
```

Mở `http://localhost:8080`, chọn **Tạo tài khoản** hoặc **Đăng nhập**, bấm
**Vào phòng**, rồi chủ phòng bấm **Bắt đầu ván**. Mỗi tab trình duyệt là một
người chơi, nên có thể mở 2–3 tab để thử trên một máy. Trả lời bằng cách
bấm vào bảng đáp án hoặc phím A–D (1–4); người chơi chính bỏ qua câu bằng
nút **Bỏ qua** hoặc phím S. `Ctrl+C` trong terminal dừng cả server và
cổng web. Nếu server đã chạy sẵn ở cổng 5500 thì chạy riêng cổng web:
`python3 web/gateway.py`.

Trình duyệt không mở được kết nối TCP thô, nên `web/gateway.py` (chỉ dùng
thư viện chuẩn Python 3.8+) phục vụ trang trong `web/static/` và nối mỗi
WebSocket với một kết nối TCP tới server C. Mỗi tin nhắn WebSocket là đúng
một dòng giao thức trong `docs/protocol.md`; cổng không đổi nội dung, nên
server C vẫn kiểm tra mọi luật chơi. Cổng web chỉ nhận WebSocket từ chính
trang của nó và mặc định chỉ lắng nghe trên 127.0.0.1. Để bạn bè cùng mạng
LAN vào chơi: `LISTEN=0.0.0.0 make web`, rồi mở `http://<IP-máy-bạn>:8080`.
Mục **Nhật ký giao thức** ở cuối trang hiện các dòng đã gửi và nhận.

`tests/integration/test_web_gateway.py` (chạy trong `make test`) kiểm tra
trang tĩnh, chặn đường dẫn lạ và Origin lạ, chuyển tiếp REGISTER, LOGIN,
JOIN, START qua WebSocket và báo lỗi khi server game chưa bật.

## Chạy dự án trong VS Code

Dự án build bằng GCC trên Linux, nên trên Windows cần mở thư mục qua WSL:

1. Cài WSL Ubuntu, rồi trong terminal Ubuntu cài công cụ:
   `sudo apt install -y build-essential gdb libssl-dev python3 valgrind gcovr clang-format`.
2. Cài VS Code trên Windows cùng extension **WSL** và **C/C++**
   (`.vscode/extensions.json` đã gợi ý sẵn).
3. Mở terminal Ubuntu, `cd` vào thư mục dự án (ổ D: là `/mnt/d/...`,
   nên clone vào `~` để build nhanh hơn) rồi chạy `code .`.
4. `Ctrl+Shift+B` chạy task **build**. `Terminal → Run Task` có các task
   **test**, **coverage**, **valgrind**, **run server**, **run client** và
   **load test suite (L1-L5)**.
5. Chạy task **play on web** rồi mở `http://localhost:8080`, mỗi tab
   trình duyệt là một người chơi. Hoặc chạy task **run server**, sau đó
   **run client** hai hoặc ba lần, mỗi client một tab terminal.
6. `F5` với cấu hình **Debug server** hoặc **Debug client** để đặt
   breakpoint bằng gdb.
