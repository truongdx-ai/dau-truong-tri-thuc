/* Ham dung chung cho cong cu kiem thu chiu tai: ket noi, doc dong co
 * timeout, dang nhap, thong ke do tre va do tai nguyen cua server. */
#include "load_common.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

double load_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

void load_sleep_ms(int milliseconds) {
    struct timespec delay = {.tv_sec = milliseconds / 1000,
                             .tv_nsec = (long)(milliseconds % 1000) * 1000000L};
    while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {
    }
}

int load_connect(const LoadConfig *config) {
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

int load_send(int fd, const char *data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        ssize_t written = send(fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return -1;
        }
        sent += (size_t)written;
    }
    return 0;
}

int load_send_line(int fd, const char *line) { return load_send(fd, line, strlen(line)); }

void load_reader_init(LineReader *reader, int fd) {
    reader->fd = fd;
    reader->length = 0;
    reader->position = 0;
}

static int take_line(LineReader *reader, char *line, size_t capacity) {
    char *start = reader->buffer + reader->position;
    char *end = memchr(start, '\n', reader->length - reader->position);
    if (end == NULL) {
        return 0;
    }
    size_t length = (size_t)(end - start);
    if (length > 0 && start[length - 1] == '\r') {
        --length;
    }
    if (length >= capacity) {
        length = capacity - 1;
    }
    memcpy(line, start, length);
    line[length] = '\0';
    reader->position = (size_t)(end - reader->buffer) + 1;
    return 1;
}

int load_read_line(LineReader *reader, char *line, size_t capacity, int timeout_ms) {
    double deadline = load_now_ms() + timeout_ms;
    for (;;) {
        if (take_line(reader, line, capacity)) {
            return 0;
        }
        memmove(reader->buffer, reader->buffer + reader->position,
                reader->length - reader->position);
        reader->length -= reader->position;
        reader->position = 0;
        if (reader->length == sizeof(reader->buffer)) {
            return -1;
        }
        int remaining = (int)(deadline - load_now_ms());
        struct pollfd pfd = {.fd = reader->fd, .events = POLLIN};
        int ready = remaining > 0 ? poll(&pfd, 1, remaining) : 0;
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0) {
            return ready == 0 ? -2 : -1;
        }
        ssize_t received = recv(reader->fd, reader->buffer + reader->length,
                                sizeof(reader->buffer) - reader->length, 0);
        if (received <= 0) {
            return -1;
        }
        reader->length += (size_t)received;
    }
}

int load_starts_with(const char *text, const char *prefix) {
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

static int is_reply(const char *line) {
    return line[0] >= '0' && line[0] <= '9' && strcmp(line, "PONG") != 0;
}

int load_request(LineReader *reader, const char *command, char *reply, size_t capacity,
                 int timeout_ms) {
    if (load_send_line(reader->fd, command) != 0) {
        return -1;
    }
    for (;;) {
        int result = load_read_line(reader, reply, capacity, timeout_ms);
        if (result != 0 || is_reply(reply)) {
            return result;
        }
    }
}

void load_username(char *user, size_t capacity, const LoadConfig *config, int index) {
    snprintf(user, capacity, "%s%03d", config->prefix, index);
}

int load_login(LineReader *reader, const char *user, double *register_ms, double *login_ms) {
    char command[128];
    char reply[LOAD_LINE_CAPACITY];
    snprintf(command, sizeof(command), "REGISTER|%s|secret\n", user);
    double started = load_now_ms();
    int status = load_request(reader, command, reply, sizeof(reply), 120000);
    if (status != 0 || !(load_starts_with(reply, "200") || load_starts_with(reply, "409"))) {
        fprintf(stderr, "%s REGISTER failed: %s\n", user, status == 0 ? reply : "no reply");
        return -1;
    }
    double registered = load_now_ms();
    snprintf(command, sizeof(command), "LOGIN|%s|secret\n", user);
    status = load_request(reader, command, reply, sizeof(reply), 120000);
    if (status != 0 || !load_starts_with(reply, "200")) {
        fprintf(stderr, "%s LOGIN failed: %s\n", user, status == 0 ? reply : "no reply");
        return -1;
    }
    if (register_ms != NULL) {
        *register_ms = registered - started;
    }
    if (login_ms != NULL) {
        *login_ms = load_now_ms() - registered;
    }
    return 0;
}

static int compare_doubles(const void *left, const void *right) {
    double a = *(const double *)left;
    double b = *(const double *)right;
    return (a > b) - (a < b);
}

static double percentile(const Samples *samples, double fraction) {
    return samples->values[(size_t)((double)(samples->count - 1) * fraction)];
}

void load_print_samples(const char *label, Samples *samples) {
    if (samples->count == 0) {
        printf("%s count=0\n", label);
        return;
    }
    qsort(samples->values, samples->count, sizeof(double), compare_doubles);
    double sum = 0.0;
    for (size_t i = 0; i < samples->count; i++) {
        sum += samples->values[i];
    }
    printf("%s count=%zu min=%.3f mean=%.3f p50=%.3f p95=%.3f p99=%.3f max=%.3f\n", label,
           samples->count, samples->values[0], sum / (double)samples->count,
           percentile(samples, 0.50), percentile(samples, 0.95), percentile(samples, 0.99),
           samples->values[samples->count - 1]);
}

int load_process_fds(pid_t pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%ld/fd", (long)pid);
    DIR *directory = opendir(path);
    if (directory == NULL) {
        return -1;
    }
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        count += entry->d_name[0] != '.';
    }
    closedir(directory);
    return count;
}

long load_process_rss_kb(pid_t pid) {
    char path[64];
    char line[256];
    snprintf(path, sizeof(path), "/proc/%ld/status", (long)pid);
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        return -1;
    }
    long rss = -1;
    while (fgets(line, sizeof(line), file) != NULL) {
        if (strncmp(line, "VmRSS:", 6) == 0) {
            rss = strtol(line + 6, NULL, 10);
            break;
        }
    }
    fclose(file);
    return rss;
}
