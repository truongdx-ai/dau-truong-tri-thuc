/* Cac kich ban tai co ban: PING (thong luong), L1 dang nhap va JOIN dong
 * thoi, L2 vuot gioi han ket noi, L4 ket noi/ngat lien tuc. */
#include "load_common.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    const LoadConfig *config;
    pthread_barrier_t *barrier;
    int index;
    int failed;
    int completed;
    double phase_started;
    double phase_ended;
    double register_ms;
    double login_ms;
    double join_ms;
    double *latencies_ms;
} Worker;

typedef void *(*WorkerMain)(void *);

static int run_workers(const LoadConfig *config, Worker *workers, WorkerMain body) {
    pthread_t *threads = calloc((size_t)config->clients, sizeof(pthread_t));
    pthread_barrier_t barrier;
    if (threads == NULL || pthread_barrier_init(&barrier, NULL, (unsigned)config->clients) != 0) {
        free(threads);
        return -1;
    }
    int result = 0;
    for (int i = 0; i < config->clients; i++) {
        workers[i].config = config;
        workers[i].barrier = &barrier;
        workers[i].index = i;
        if (pthread_create(&threads[i], NULL, body, &workers[i]) != 0) {
            fprintf(stderr, "Cannot start thread %d\n", i);
            exit(1);
        }
    }
    for (int i = 0; i < config->clients; i++) {
        pthread_join(threads[i], NULL);
        result += workers[i].failed;
    }
    pthread_barrier_destroy(&barrier);
    free(threads);
    return result;
}

static void *ping_worker(void *argument) {
    Worker *worker = argument;
    char user[LOAD_USER_CAPACITY];
    char line[LOAD_LINE_CAPACITY];
    LineReader reader;
    load_username(user, sizeof(user), worker->config, worker->index);
    int fd = load_connect(worker->config);
    load_reader_init(&reader, fd);
    int ready = fd >= 0 && load_login(&reader, user, NULL, NULL) == 0;
    pthread_barrier_wait(worker->barrier);
    worker->failed = !ready;
    worker->phase_started = load_now_ms();
    for (int i = 0; ready && i < worker->config->requests; i++) {
        double started = load_now_ms();
        if (load_send_line(fd, "PING\n") != 0 ||
            load_read_line(&reader, line, sizeof(line), 10000) || strcmp(line, "PONG") != 0) {
            worker->failed = 1;
            break;
        }
        worker->latencies_ms[worker->completed++] = load_now_ms() - started;
    }
    worker->phase_ended = load_now_ms();
    if (fd >= 0) {
        load_send_line(fd, "LOGOUT\n");
        close(fd);
    }
    return NULL;
}

int load_run_ping(const LoadConfig *config) {
    Worker *workers = calloc((size_t)config->clients, sizeof(Worker));
    double *latencies = calloc((size_t)config->clients * (size_t)config->requests, sizeof(double));
    if (workers == NULL || latencies == NULL) {
        return 1;
    }
    for (int i = 0; i < config->clients; i++) {
        workers[i].latencies_ms = latencies + (size_t)i * (size_t)config->requests;
    }
    double started = load_now_ms();
    int failures = run_workers(config, workers, ping_worker);
    double phase_started = 0.0, phase_ended = 0.0;
    size_t total = 0;
    for (int i = 0; i < config->clients; i++) {
        if (workers[i].completed > 0 &&
            (phase_started == 0.0 || workers[i].phase_started < phase_started)) {
            phase_started = workers[i].phase_started;
        }
        if (workers[i].phase_ended > phase_ended) {
            phase_ended = workers[i].phase_ended;
        }
        memmove(latencies + total, workers[i].latencies_ms,
                (size_t)workers[i].completed * sizeof(double));
        total += (size_t)workers[i].completed;
    }
    double ping_ms = phase_ended - phase_started;
    printf("scenario=ping clients=%d requests_per_client=%d failures=%d\n", config->clients,
           config->requests, failures);
    printf("completed_requests=%zu elapsed_ms=%.1f ping_phase_ms=%.1f throughput_rps=%.1f\n", total,
           load_now_ms() - started, ping_ms, ping_ms > 0 ? (double)total / (ping_ms / 1000.0) : 0);
    Samples samples = {latencies, total};
    load_print_samples("latency_ms", &samples);
    free(latencies);
    free(workers);
    return failures > 0;
}

static void *join_worker(void *argument) {
    Worker *worker = argument;
    char user[LOAD_USER_CAPACITY];
    char reply[LOAD_LINE_CAPACITY];
    LineReader reader;
    load_username(user, sizeof(user), worker->config, worker->index);
    int fd = load_connect(worker->config);
    if (fd < 0) {
        fprintf(stderr, "%s connect failed\n", user);
    }
    load_reader_init(&reader, fd);
    pthread_barrier_wait(worker->barrier);
    int ready = fd >= 0 && load_login(&reader, user, &worker->register_ms, &worker->login_ms) == 0;
    pthread_barrier_wait(worker->barrier);
    double started = load_now_ms();
    if (ready && (load_request(&reader, "JOIN\n", reply, sizeof(reply), 10000) != 0 ||
                  !load_starts_with(reply, "200"))) {
        fprintf(stderr, "%s JOIN failed: %s\n", user, reply);
        ready = 0;
    }
    worker->join_ms = load_now_ms() - started;
    worker->failed = !ready;
    pthread_barrier_wait(worker->barrier);
    if (fd >= 0) {
        load_request(&reader, "LOGOUT\n", reply, sizeof(reply), 10000);
        close(fd);
    }
    return NULL;
}

int load_run_join(const LoadConfig *config) {
    Worker *workers = calloc((size_t)config->clients, sizeof(Worker));
    double *values = calloc((size_t)config->clients * 3, sizeof(double));
    if (workers == NULL || values == NULL) {
        return 1;
    }
    double started = load_now_ms();
    int failures = run_workers(config, workers, join_worker);
    Samples phases[3] = {
        {values, 0}, {values + config->clients, 0}, {values + 2 * config->clients, 0}};
    for (int i = 0; i < config->clients; i++) {
        if (!workers[i].failed) {
            phases[0].values[phases[0].count++] = workers[i].register_ms;
            phases[1].values[phases[1].count++] = workers[i].login_ms;
            phases[2].values[phases[2].count++] = workers[i].join_ms;
        }
    }
    printf("scenario=join clients=%d succeeded=%d failures=%d elapsed_ms=%.1f\n", config->clients,
           config->clients - failures, failures, load_now_ms() - started);
    load_print_samples("register_ms", &phases[0]);
    load_print_samples("login_ms", &phases[1]);
    load_print_samples("join_ms", &phases[2]);
    free(values);
    free(workers);
    return failures > 0;
}

static void print_resources(const char *label, const LoadConfig *config) {
    if (config->server_pid > 0) {
        printf("%s server_fds=%d server_rss_kb=%ld\n", label, load_process_fds(config->server_pid),
               load_process_rss_kb(config->server_pid));
    }
}

static int ping_once(int fd) {
    LineReader reader;
    char line[LOAD_LINE_CAPACITY];
    load_reader_init(&reader, fd);
    return load_send_line(fd, "PING\n") == 0 &&
           load_read_line(&reader, line, sizeof(line), 3000) == 0 && strcmp(line, "PONG") == 0;
}

int load_run_overflow(const LoadConfig *config) {
    int *fds = calloc((size_t)config->clients, sizeof(int));
    if (fds == NULL) {
        return 1;
    }
    print_resources("before", config);
    int served = 0, rejected = 0, failed = 0;
    for (int i = 0; i < config->clients; i++) {
        fds[i] = load_connect(config);
    }
    for (int i = 0; i < config->clients; i++) {
        if (fds[i] < 0) {
            failed++;
        } else if (ping_once(fds[i])) {
            served++;
        } else {
            rejected++;
        }
    }
    print_resources("loaded", config);
    int still_served = 0;
    for (int i = 0; i < config->clients; i++) {
        if (fds[i] >= 0 && i < 100) {
            still_served += ping_once(fds[i]);
        }
        if (fds[i] >= 0) {
            close(fds[i]);
        }
    }
    load_sleep_ms(300);
    int fresh = load_connect(config);
    int alive = fresh >= 0 && ping_once(fresh);
    if (fresh >= 0) {
        close(fresh);
    }
    print_resources("after", config);
    printf("scenario=overflow attempted=%d served=%d rejected=%d connect_failed=%d "
           "served_again=%d alive_after=%d\n",
           config->clients, served, rejected, failed, still_served, alive);
    free(fds);
    int expected = config->clients < 100 ? config->clients : 100;
    return !(served == expected && alive && still_served == expected);
}

int load_run_churn(const LoadConfig *config) {
    int clean = 0, abrupt = 0, failures = 0;
    print_resources("before", config);
    double started = load_now_ms();
    for (int i = 0; i < config->requests; i++) {
        int fd = load_connect(config);
        if (fd < 0) {
            failures++;
            continue;
        }
        if (i % 2 == 0) {
            int ok = ping_once(fd);
            clean += ok;
            failures += !ok;
        } else {
            load_send_line(fd, "PI");
            abrupt++;
        }
        close(fd);
        if ((i + 1) % 1000 == 0) {
            char label[32];
            snprintf(label, sizeof(label), "after_%d", i + 1);
            print_resources(label, config);
        }
    }
    double elapsed = load_now_ms() - started;
    load_sleep_ms(300);
    int fd = load_connect(config);
    int alive = fd >= 0 && ping_once(fd);
    if (fd >= 0) {
        close(fd);
    }
    load_sleep_ms(200);
    print_resources("final", config);
    printf("scenario=churn cycles=%d clean=%d abrupt=%d failures=%d elapsed_ms=%.1f "
           "connections_per_s=%.1f alive_after=%d\n",
           config->requests, clean, abrupt, failures, elapsed,
           (double)config->requests / (elapsed / 1000.0), alive);
    return failures > 0 || !alive;
}
