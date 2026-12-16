/* Kich ban L5: gui du lieu xau toi server va xac nhan server tra loi dung
 * ma loi, giu ket noi on dinh va van phuc vu cac ket noi khac. */
#include "load_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LONG_LINE_LENGTH 2000

typedef struct {
    const char *name;
    int passed;
    int failed;
} BadCase;

/* Read the next numbered reply and check its prefix. */
static int expect_reply(LineReader *reader, const char *prefix) {
    char line[LOAD_LINE_CAPACITY];
    for (;;) {
        if (load_read_line(reader, line, sizeof(line), 3000) != 0) {
            return 0;
        }
        if (strcmp(line, "PONG") == 0 || (line[0] >= '0' && line[0] <= '9')) {
            return load_starts_with(line, prefix);
        }
    }
}

static int still_answers_ping(int fd, LineReader *reader) {
    return load_send_line(fd, "PING\n") == 0 && expect_reply(reader, "PONG");
}

static int case_long_line(int fd, LineReader *reader) {
    char *line = malloc(LONG_LINE_LENGTH + 2);
    if (line == NULL) {
        return 0;
    }
    memset(line, 'A', LONG_LINE_LENGTH);
    line[LONG_LINE_LENGTH] = '\n';
    int ok = load_send(fd, line, LONG_LINE_LENGTH + 1) == 0 && expect_reply(reader, "400");
    free(line);
    return ok && still_answers_ping(fd, reader);
}

static int case_payload(int fd, LineReader *reader, const char *data, size_t length,
                        const char *prefix) {
    return load_send(fd, data, length) == 0 && expect_reply(reader, prefix) &&
           still_answers_ping(fd, reader);
}

static int case_byte_by_byte(int fd, LineReader *reader) {
    const char *line = "PING\n";
    for (size_t i = 0; line[i] != '\0'; i++) {
        if (load_send(fd, line + i, 1) != 0) {
            return 0;
        }
        load_sleep_ms(2);
    }
    return expect_reply(reader, "PONG");
}

static int case_pipelined(int fd, LineReader *reader) {
    const char *burst = "PING\nPING\nPING\nPING\nPING\n";
    if (load_send_line(fd, burst) != 0) {
        return 0;
    }
    for (int i = 0; i < 5; i++) {
        if (!expect_reply(reader, "PONG")) {
            return 0;
        }
    }
    return 1;
}

static int case_binary(int fd, LineReader *reader, unsigned *seed) {
    char junk[513];
    for (size_t i = 0; i < sizeof(junk) - 1; i++) {
        char byte = (char)(rand_r(seed) & 0xff);
        junk[i] = byte == '\n' ? 'x' : byte;
    }
    junk[0] = '\0';
    junk[sizeof(junk) - 1] = '\n';
    return case_payload(fd, reader, junk, sizeof(junk), "400");
}

static int run_case(const LoadConfig *config, int which, unsigned *seed) {
    int fd = load_connect(config);
    if (fd < 0) {
        return 0;
    }
    LineReader reader;
    load_reader_init(&reader, fd);
    int ok = 0;
    switch (which) {
    case 0:
        ok = case_long_line(fd, &reader);
        break;
    case 1:
        ok = case_payload(fd, &reader, "HELLO|world\n", 12, "400");
        break;
    case 2:
        ok = case_payload(fd, &reader, "LOGIN||\n", 8, "400");
        break;
    case 3:
        ok = case_payload(fd, &reader, "PI\0NG\n", 6, "400");
        break;
    case 4:
        ok = case_payload(fd, &reader, "ANSWER|1|A\n", 11, "401");
        break;
    case 5:
        ok = case_payload(fd, &reader, "PING\r\n", 6, "PONG");
        break;
    case 6:
        ok = case_byte_by_byte(fd, &reader);
        break;
    case 7:
        ok = case_pipelined(fd, &reader);
        break;
    case 8:
        ok = case_binary(fd, &reader, seed);
        break;
    default:
        ok = load_send_line(fd, "REGISTER|half") == 0;
        break;
    }
    close(fd);
    return ok;
}

int load_run_bad(const LoadConfig *config) {
    BadCase cases[] = {{"long_line_2000B", 0, 0},      {"unknown_command", 0, 0},
                       {"empty_fields", 0, 0},         {"nul_byte", 0, 0},
                       {"answer_without_login", 0, 0}, {"crlf_line", 0, 0},
                       {"byte_by_byte", 0, 0},         {"pipelined_burst", 0, 0},
                       {"binary_junk", 0, 0},          {"close_mid_line", 0, 0}};
    size_t count = sizeof(cases) / sizeof(cases[0]);
    unsigned seed = 4062;
    int before_fds = config->server_pid > 0 ? load_process_fds(config->server_pid) : -1;
    for (int round = 0; round < config->requests; round++) {
        for (size_t i = 0; i < count; i++) {
            if (run_case(config, (int)i, &seed)) {
                cases[i].passed++;
            } else {
                cases[i].failed++;
            }
        }
    }
    load_sleep_ms(300);
    int fd = load_connect(config);
    LineReader reader;
    load_reader_init(&reader, fd);
    int alive = fd >= 0 && still_answers_ping(fd, &reader);
    if (fd >= 0) {
        close(fd);
    }
    int failures = 0;
    for (size_t i = 0; i < count; i++) {
        printf("case=%s passed=%d failed=%d\n", cases[i].name, cases[i].passed, cases[i].failed);
        failures += cases[i].failed;
    }
    load_sleep_ms(200);
    int after_fds = config->server_pid > 0 ? load_process_fds(config->server_pid) : -1;
    printf("scenario=bad rounds=%d cases=%zu failures=%d alive_after=%d server_fds_before=%d "
           "server_fds_after=%d\n",
           config->requests, count, failures, alive, before_fds, after_fds);
    return failures > 0 || !alive;
}
