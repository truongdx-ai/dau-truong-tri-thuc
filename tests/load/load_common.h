#ifndef DTTT_LOAD_COMMON_H
#define DTTT_LOAD_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define LOAD_LINE_CAPACITY 1100
#define LOAD_USER_CAPACITY 33

typedef struct {
    const char *host;
    uint16_t port;
    int clients;
    int requests;
    pid_t server_pid;
    const char *questions;
    int correct_percent;
    int game_timeout_s;
    const char *prefix;
} LoadConfig;

/* Buffered line reader over a blocking TCP socket with per-call timeout. */
typedef struct {
    int fd;
    char buffer[8192];
    size_t length;
    size_t position;
} LineReader;

typedef struct {
    double *values;
    size_t count;
} Samples;

double load_now_ms(void);
void load_sleep_ms(int milliseconds);
int load_connect(const LoadConfig *config);
int load_send(int fd, const char *data, size_t length);
int load_send_line(int fd, const char *line);
void load_reader_init(LineReader *reader, int fd);
/* Return 0 with a line (without LF/CR), -1 on EOF/error, -2 on timeout. */
int load_read_line(LineReader *reader, char *line, size_t capacity, int timeout_ms);
/* Send a command and wait for the next numbered reply, skipping pushed events. */
int load_request(LineReader *reader, const char *command, char *reply, size_t capacity,
                 int timeout_ms);
/* REGISTER (200 or 409 accepted) then LOGIN; return 0 when logged in. */
int load_login(LineReader *reader, const char *user, double *register_ms, double *login_ms);
void load_username(char *user, size_t capacity, const LoadConfig *config, int index);
int load_starts_with(const char *text, const char *prefix);

void load_print_samples(const char *label, Samples *samples);
/* Number of open descriptors and resident memory of a process, -1 if unknown. */
int load_process_fds(pid_t pid);
long load_process_rss_kb(pid_t pid);

int load_run_ping(const LoadConfig *config);
int load_run_join(const LoadConfig *config);
int load_run_overflow(const LoadConfig *config);
int load_run_churn(const LoadConfig *config);
int load_run_game(const LoadConfig *config);
int load_run_bad(const LoadConfig *config);

#endif
