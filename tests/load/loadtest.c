/* Cong cu kiem thu chiu tai: mo nhieu ket noi TCP dong thoi toi server,
 * dang ky, dang nhap roi gui PING lien tiep va do do tre tung phan hoi. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define LINE_CAPACITY 1024
#define USERNAME_CAPACITY 32

typedef struct {
    const char *host;
    uint16_t port;
    int requests;
} Config;

typedef struct {
    const Config *config;
    pthread_barrier_t *barrier;
    int index;
    int connect_failed;
    int protocol_failed;
    int completed;
    double phase_started;
    double phase_ended;
    double *latencies_ms;
} Worker;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static int read_line(int fd, char *line, size_t capacity) {
    size_t used = 0;
    while (used + 1 < capacity) {
        char byte;
        ssize_t received = recv(fd, &byte, 1, 0);
        if (received <= 0) {
            return -1;
        }
        if (byte == '\n') {
            line[used] = '\0';
            return 0;
        }
        line[used++] = byte;
    }
    return -1;
}

static int send_line(int fd, const char *line) {
    size_t length = strlen(line);
    size_t sent = 0;
    while (sent < length) {
        ssize_t written = send(fd, line + sent, length - sent, 0);
        if (written <= 0) {
            return -1;
        }
        sent += (size_t)written;
    }
    return 0;
}

static int expect_prefix(int fd, const char *command, const char *prefix, const char *fallback) {
    char line[LINE_CAPACITY];
    if (send_line(fd, command) != 0 || read_line(fd, line, sizeof(line)) != 0) {
        return -1;
    }
    if (strncmp(line, prefix, strlen(prefix)) == 0) {
        return 0;
    }
    if (fallback != NULL && strncmp(line, fallback, strlen(fallback)) == 0) {
        return 0;
    }
    return -1;
}

static int connect_to(const Config *config) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(config->port);
    if (inet_pton(AF_INET, config->host, &address.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void *worker_run(void *argument) {
    Worker *worker = argument;
    const Config *config = worker->config;
    char command[LINE_CAPACITY];
    char user[USERNAME_CAPACITY];
    snprintf(user, sizeof(user), "load%03d", worker->index);

    int fd = connect_to(config);
    if (fd < 0) {
        worker->connect_failed = 1;
        pthread_barrier_wait(worker->barrier);
        return NULL;
    }
    snprintf(command, sizeof(command), "REGISTER|%s|secret\n", user);
    int ready = expect_prefix(fd, command, "200", "409") == 0;
    if (ready) {
        snprintf(command, sizeof(command), "LOGIN|%s|secret\n", user);
        ready = expect_prefix(fd, command, "200", NULL) == 0;
    }
    pthread_barrier_wait(worker->barrier);
    if (!ready) {
        worker->protocol_failed = 1;
        close(fd);
        return NULL;
    }
    worker->phase_started = now_ms();
    for (int i = 0; i < config->requests; i++) {
        char line[LINE_CAPACITY];
        double started = now_ms();
        if (send_line(fd, "PING\n") != 0 || read_line(fd, line, sizeof(line)) != 0 ||
            strcmp(line, "PONG") != 0) {
            worker->protocol_failed = 1;
            close(fd);
            return NULL;
        }
        worker->latencies_ms[worker->completed++] = now_ms() - started;
    }
    worker->phase_ended = now_ms();
    send_line(fd, "LOGOUT\n");
    close(fd);
    return NULL;
}

static int compare_doubles(const void *left, const void *right) {
    double a = *(const double *)left;
    double b = *(const double *)right;
    return (a > b) - (a < b);
}

static double percentile(const double *sorted, size_t count, double fraction) {
    size_t position = (size_t)((double)(count - 1) * fraction);
    return sorted[position];
}

int main(int argc, char **argv) {
    Config config = {"127.0.0.1", 5500, 50};
    int clients = 100;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "-h") == 0) {
            config.host = argv[i + 1];
        } else if (strcmp(argv[i], "-p") == 0) {
            config.port = (uint16_t)atoi(argv[i + 1]);
        } else if (strcmp(argv[i], "-c") == 0) {
            clients = atoi(argv[i + 1]);
        } else if (strcmp(argv[i], "-n") == 0) {
            config.requests = atoi(argv[i + 1]);
        } else {
            fprintf(stderr, "Usage: %s [-h host] [-p port] [-c clients] [-n requests]\n", argv[0]);
            return 1;
        }
    }
    if (clients < 1 || clients > 1000 || config.requests < 1) {
        fprintf(stderr, "Invalid client or request count\n");
        return 1;
    }

    Worker *workers = calloc((size_t)clients, sizeof(Worker));
    pthread_t *threads = calloc((size_t)clients, sizeof(pthread_t));
    double *latencies = calloc((size_t)clients * (size_t)config.requests, sizeof(double));
    if (workers == NULL || threads == NULL || latencies == NULL) {
        fprintf(stderr, "Out of memory\n");
        return 1;
    }
    pthread_barrier_t barrier;
    pthread_barrier_init(&barrier, NULL, (unsigned)clients);

    double started = now_ms();
    for (int i = 0; i < clients; i++) {
        workers[i].config = &config;
        workers[i].barrier = &barrier;
        workers[i].index = i;
        workers[i].latencies_ms = latencies + (size_t)i * (size_t)config.requests;
        if (pthread_create(&threads[i], NULL, worker_run, &workers[i]) != 0) {
            fprintf(stderr, "Cannot start thread %d\n", i);
            return 1;
        }
    }
    int connect_failures = 0;
    int protocol_failures = 0;
    size_t total = 0;
    double phase_started = 0.0;
    double phase_ended = 0.0;
    for (int i = 0; i < clients; i++) {
        pthread_join(threads[i], NULL);
        connect_failures += workers[i].connect_failed;
        protocol_failures += workers[i].protocol_failed;
        if (workers[i].completed > 0) {
            if (phase_started == 0.0 || workers[i].phase_started < phase_started) {
                phase_started = workers[i].phase_started;
            }
            if (workers[i].phase_ended > phase_ended) {
                phase_ended = workers[i].phase_ended;
            }
        }
        memmove(latencies + total, workers[i].latencies_ms,
                (size_t)workers[i].completed * sizeof(double));
        total += (size_t)workers[i].completed;
    }
    double elapsed_ms = now_ms() - started;
    double ping_ms = phase_ended - phase_started;
    pthread_barrier_destroy(&barrier);

    printf("clients=%d requests_per_client=%d\n", clients, config.requests);
    printf("connect_failures=%d protocol_failures=%d\n", connect_failures, protocol_failures);
    printf("completed_requests=%zu elapsed_ms=%.1f login_phase_ms=%.1f ping_phase_ms=%.1f\n", total,
           elapsed_ms, elapsed_ms - ping_ms, ping_ms);
    if (total > 0 && ping_ms > 0.0) {
        qsort(latencies, total, sizeof(double), compare_doubles);
        double sum = 0.0;
        for (size_t i = 0; i < total; i++) {
            sum += latencies[i];
        }
        printf("throughput_rps=%.1f\n", (double)total / (ping_ms / 1000.0));
        printf("latency_ms min=%.3f mean=%.3f p50=%.3f p95=%.3f p99=%.3f max=%.3f\n", latencies[0],
               sum / (double)total, percentile(latencies, total, 0.50),
               percentile(latencies, total, 0.95), percentile(latencies, total, 0.99),
               latencies[total - 1]);
    }
    free(latencies);
    free(threads);
    free(workers);
    return connect_failures + protocol_failures > 0 ? 1 : 0;
}
