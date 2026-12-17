/* Server đa luồng.
 *
 * - Luồng chính (net_run) chờ kết nối mới bằng accept() và tạo cho mỗi client
 *   một luồng riêng; kết nối thứ 101 bị đóng ngay.
 * - Mỗi luồng client tự đọc socket của mình (recv), tách dòng và xử lý lệnh.
 * - Một luồng hẹn giờ xử lý mốc 30/60 giây của lượt chơi và hết hạn phiên.
 *
 * Trạng thái dùng chung (phòng chờ, phiên, ván chơi, bộ đệm ghi của các client)
 * được bảo vệ bởi một mutex duy nhất, nên các lệnh vẫn được áp dụng lần lượt
 * như trước. Riêng việc băm mật khẩu PBKDF2 chạy ngoài khoá, nhờ vậy một người
 * đang đăng nhập không làm những người chơi khác phải chờ. */
#include "net.h"
#include "dispatcher.h"
#include "linebuf.h"
#include "log.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define OUTPUT_CAPACITY 131072
#define CLIENT_POLL_MS 50
#define TIMER_MAX_SLEEP_MS 50
#define THREAD_STACK_BYTES (256 * 1024)

typedef struct Server Server;

typedef struct {
    Server *server;
    size_t slot;
    int fd;
    pthread_t thread;
    int has_thread;
    int finished;
    int closing;
    Linebuf input;
    int invalid;
    int failed;
    int eof;
    size_t length;
    size_t sent;
    char output[OUTPUT_CAPACITY];
} Client;

struct Server {
    pthread_mutex_t lock;
    sem_t hashing;
    Client clients[SESSION_LIMIT];
    Dispatcher dispatcher;
    const volatile sig_atomic_t *stop;
    int64_t idle_timeout;
    atomic_int fatal;
    atomic_int halt;
};

static int nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int net_listen(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    int reuse = 1;
    struct sockaddr_in address = {
        .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0 ||
        nonblocking(fd) < 0 || bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(fd, SESSION_LIMIT) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

static int retryable(void) { return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK; }

static int64_t monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
        return -1;
    }
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Chỉ luồng chính đọc cờ stop của tín hiệu; các luồng khác đọc cờ halt. */
static int stopping(Server *server) {
    return atomic_load(&server->halt) || atomic_load(&server->fatal);
}

/* Gọi khi đang giữ khoá. Đẩy dữ liệu đang chờ xuống socket mà không chặn. */
static int flush_pending(Client *client) {
    while (client->sent < client->length) {
        ssize_t n = send(client->fd, client->output + client->sent, client->length - client->sent,
                         MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return n < 0 && retryable() ? 0 : -1;
        }
        client->sent += (size_t)n;
    }
    client->sent = client->length = 0;
    return 0;
}

/* Gọi khi đang giữ khoá, từ bất kỳ luồng nào (trả lời, broadcast, hẹn giờ). */
static int emit(void *context, size_t slot, const char *line) {
    Server *server = context;
    Client *client = &server->clients[slot];
    if (client->fd < 0) {
        return -1;
    }
    size_t length = strlen(line);
    size_t pending = client->length - client->sent;
    if (length > sizeof(client->output) - pending) {
        client->failed = 1;
        return -1;
    }
    memmove(client->output, client->output + client->sent, pending);
    memcpy(client->output + pending, line, length);
    client->length = pending + length;
    client->sent = 0;
    if (flush_pending(client) < 0) {
        client->failed = 1;
        return -1;
    }
    return 0;
}

/* PBKDF2 chạy ngoài khoá: dispatcher gọi hai hàm này quanh việc băm mật khẩu.
 * Semaphore giới hạn số luồng băm cùng lúc, chừa một lõi CPU cho các luồng
 * vào/ra để người đang chơi không bị chậm khi nhiều người đăng nhập. */
static void release(void *context) {
    Server *server = context;
    pthread_mutex_unlock(&server->lock);
    while (sem_wait(&server->hashing) < 0 && errno == EINTR) {
    }
}

static void acquire(void *context) {
    Server *server = context;
    sem_post(&server->hashing);
    pthread_mutex_lock(&server->lock);
}

static unsigned hashing_slots(void) {
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    return cores > 2 ? (unsigned)(cores - 1) : 1U;
}

/* Gọi khi đang giữ khoá: đưa từng byte vào bộ tách dòng và xử lý lệnh hoàn chỉnh. */
static int handle_bytes(Server *server, Client *client, const char *bytes, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        client->invalid |= bytes[i] == '\0';
        LinebufResult result = linebuf_feed(&client->input, bytes[i]);
        if (result == LINEBUF_TOO_LONG || (result == LINEBUF_READY && client->invalid)) {
            emit(server, client->slot, "400|BAD_REQUEST\n");
        } else if (result == LINEBUF_READY) {
            int64_t now = server->dispatcher.config->now_ms();
            if (now < 0) {
                atomic_store(&server->fatal, 1);
                return -1;
            }
            server->dispatcher.now = now;
            dispatcher_command(&server->dispatcher, client->slot, client->input.data, now);
        }
        if (bytes[i] == '\n') {
            client->invalid = 0;
        }
        if (client->failed || client->closing) {
            return -1;
        }
    }
    return 0;
}

/* Một vòng của luồng client. Trả về -1 khi kết nối cần đóng. */
static int serve_once(Server *server, Client *client) {
    pthread_mutex_lock(&server->lock);
    int done = stopping(server) || client->closing || client->failed ||
               (client->eof && client->length == client->sent);
    short events =
        (short)((client->eof ? 0 : POLLIN) | (client->length > client->sent ? POLLOUT : 0));
    pthread_mutex_unlock(&server->lock);
    if (done) {
        return -1;
    }
    struct pollfd pfd = {.fd = client->fd, .events = events};
    int ready = poll(&pfd, 1, CLIENT_POLL_MS);
    if (ready < 0) {
        return errno == EINTR ? 0 : -1;
    }
    if (ready == 0) {
        return 0;
    }
    if ((pfd.revents & (POLLERR | POLLNVAL)) || (pfd.revents & (POLLHUP | POLLIN)) == POLLHUP) {
        return -1;
    }
    int result = 0;
    if (pfd.revents & POLLOUT) {
        pthread_mutex_lock(&server->lock);
        result = flush_pending(client);
        pthread_mutex_unlock(&server->lock);
    }
    if (result == 0 && (pfd.revents & (POLLIN | POLLHUP))) {
        char bytes[4096];
        ssize_t n = recv(client->fd, bytes, sizeof(bytes), 0);
        if (n < 0) {
            return retryable() ? 0 : -1;
        }
        pthread_mutex_lock(&server->lock);
        if (n == 0) {
            client->eof = 1;
        } else {
            result = handle_bytes(server, client, bytes, (size_t)n);
        }
        pthread_mutex_unlock(&server->lock);
    }
    return result;
}

static void *client_main(void *argument) {
    Client *client = argument;
    Server *server = client->server;
    while (serve_once(server, client) == 0) {
    }
    pthread_mutex_lock(&server->lock);
    dispatcher_disconnect(&server->dispatcher, client->slot);
    close(client->fd);
    client->fd = -1;
    client->finished = 1;
    pthread_mutex_unlock(&server->lock);
    return NULL;
}

/* Luồng hẹn giờ: kết thúc lượt khi hết 30/60 giây và đóng phiên quá hạn. */
static int tick_once(Server *server) {
    const NetConfig *config = server->dispatcher.config;
    pthread_mutex_lock(&server->lock);
    int64_t now = config->now_ms();
    if (now < 0) {
        atomic_store(&server->fatal, 1);
        pthread_mutex_unlock(&server->lock);
        return -1;
    }
    server->dispatcher.now = now;
    dispatcher_tick(&server->dispatcher, now);
    for (size_t i = 0; i < SESSION_LIMIT; ++i) {
        Client *client = &server->clients[i];
        if (client->fd < 0 || client->closing ||
            !session_expired(&server->dispatcher.lobby.sessions[i], now, server->idle_timeout)) {
            continue;
        }
        if (log_event(config->log, LOG_INFO, "SESSION expired") < 0) {
            fputs("Could not write expiration log\n", stderr);
        }
        client->closing = 1;
        shutdown(client->fd, SHUT_RDWR);
    }
    int wait = game_poll_timeout(&server->dispatcher.game, now);
    pthread_mutex_unlock(&server->lock);
    return wait >= 0 && wait < TIMER_MAX_SLEEP_MS ? wait : TIMER_MAX_SLEEP_MS;
}

static void *timer_main(void *argument) {
    Server *server = argument;
    while (!stopping(server)) {
        int wait = tick_once(server);
        if (wait < 0) {
            break;
        }
        struct timespec delay = {.tv_sec = 0, .tv_nsec = (long)(wait > 0 ? wait : 1) * 1000000L};
        nanosleep(&delay, NULL);
    }
    return NULL;
}

/* Luồng mới chặn mọi tín hiệu, nên SIGINT/SIGTERM luôn đến luồng chính. */
static int start_thread(pthread_t *thread, void *(*body)(void *), void *argument) {
    pthread_attr_t attributes;
    if (pthread_attr_init(&attributes) != 0) {
        return -1;
    }
    pthread_attr_setstacksize(&attributes, THREAD_STACK_BYTES);
    sigset_t all, previous;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &previous);
    int result = pthread_create(thread, &attributes, body, argument);
    pthread_sigmask(SIG_SETMASK, &previous, NULL);
    pthread_attr_destroy(&attributes);
    return result == 0 ? 0 : -1;
}

/* Gọi khi đang giữ khoá: tìm chỗ trống, thu dọn luồng cũ của chỗ đó. */
static Client *reserve_slot(Server *server) {
    for (size_t i = 0; i < SESSION_LIMIT; ++i) {
        Client *client = &server->clients[i];
        if (client->fd >= 0 || (client->has_thread && !client->finished)) {
            continue;
        }
        if (client->has_thread) {
            pthread_join(client->thread, NULL);
        }
        *client = (Client){.server = server, .slot = i, .fd = -1};
        return client;
    }
    return NULL;
}

static void accept_client(Server *server, int listener) {
    int fd = accept(listener, NULL, NULL);
    if (fd < 0) {
        return;
    }
    /* Dòng nhỏ không phải chờ ACK trễ: tốc độ trả lời quyết định vai trò. */
    int one = 1;
    if (nonblocking(fd) < 0 || setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) < 0) {
        close(fd);
        return;
    }
    pthread_mutex_lock(&server->lock);
    Client *client = reserve_slot(server);
    if (client != NULL) {
        client->fd = fd;
        client->has_thread = start_thread(&client->thread, client_main, client) == 0;
        if (!client->has_thread) {
            client->fd = -1;
        }
    }
    pthread_mutex_unlock(&server->lock);
    if (client == NULL || !client->has_thread) {
        close(fd);
    }
}

static int accept_loop(Server *server, int listener) {
    while (!*server->stop && !atomic_load(&server->fatal)) {
        struct pollfd pfd = {.fd = listener, .events = POLLIN};
        int ready = poll(&pfd, 1, 100);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            return -1;
        }
        if (pfd.revents & POLLIN) {
            accept_client(server, listener);
        }
    }
    return atomic_load(&server->fatal) ? -1 : 0;
}

static void stop_clients(Server *server, int failed) {
    if (failed) {
        atomic_store(&server->fatal, 1);
    }
    atomic_store(&server->halt, 1);
    pthread_mutex_lock(&server->lock);
    for (size_t i = 0; i < SESSION_LIMIT; ++i) {
        if (server->clients[i].fd >= 0) {
            shutdown(server->clients[i].fd, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&server->lock);
    for (size_t i = 0; i < SESSION_LIMIT; ++i) {
        if (server->clients[i].has_thread) {
            pthread_join(server->clients[i].thread, NULL);
        }
    }
}

int net_run(int listener, const volatile sig_atomic_t *stop, const NetConfig *config) {
    /* Dùng chung một đồng hồ cho xử lý lệnh, kể cả khi xác thực chậm. */
    NetConfig runtime = *config;
    if (runtime.now_ms == NULL) {
        runtime.now_ms = monotonic_ms;
    }
    Server *server = calloc(1, sizeof(*server));
    if (server == NULL) {
        return -1;
    }
    if (pthread_mutex_init(&server->lock, NULL) != 0) {
        free(server);
        return -1;
    }
    if (sem_init(&server->hashing, 0, hashing_slots()) != 0) {
        pthread_mutex_destroy(&server->lock);
        free(server);
        return -1;
    }
    server->stop = stop;
    server->idle_timeout = runtime.idle_timeout_ms > 0 ? runtime.idle_timeout_ms : SESSION_IDLE_MS;
    server->dispatcher = (Dispatcher){
        .config = &runtime, .emit = emit, .context = server, .unlock = release, .relock = acquire};
    for (size_t i = 0; i < SESSION_LIMIT; ++i) {
        server->clients[i] = (Client){.server = server, .slot = i, .fd = -1};
    }
    pthread_t timer;
    int result = -1;
    if (start_thread(&timer, timer_main, server) == 0) {
        result = accept_loop(server, listener);
        stop_clients(server, result < 0);
        pthread_join(timer, NULL);
    }
    result = atomic_load(&server->fatal) ? -1 : result;
    sem_destroy(&server->hashing);
    pthread_mutex_destroy(&server->lock);
    free(server);
    return result;
}
