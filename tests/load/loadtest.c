/* Cong cu kiem thu chiu tai cho server Dau truong tri thuc.
 * Moi kich ban duoc chon bang -m; xem docs/load-test-report.md. */
#include "load_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;
    int (*run)(const LoadConfig *config);
    const char *summary;
} Scenario;

static const Scenario scenarios[] = {
    {"ping", load_run_ping, "dang nhap roi gui PING lien tiep, do thong luong va do tre"},
    {"join", load_run_join, "L1: cac client cung REGISTER, LOGIN, JOIN dong thoi"},
    {"overflow", load_run_overflow, "L2: mo nhieu hon 100 ket noi, kiem tra tu choi phan vuot"},
    {"game", load_run_game, "L3: choi tron mot van, do broadcast QUESTION"},
    {"churn", load_run_churn, "L4: ket noi/ngat lien tuc (-n lan), theo doi fd va RAM"},
    {"bad", load_run_bad, "L5: du lieu xau, -n vong moi loai"},
};

static void usage(const char *program) {
    fprintf(stderr,
            "Usage: %s [-m mode] [-h host] [-p port] [-c clients] [-n requests]\n"
            "          [-P server_pid] [-q questions.txt] [-r correct_percent]\n"
            "          [-t game_timeout_s] [-u user_prefix]\nModes:\n",
            program);
    for (size_t i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
        fprintf(stderr, "  %-9s %s\n", scenarios[i].name, scenarios[i].summary);
    }
}

static int apply_option(LoadConfig *config, const char **mode, char flag, const char *value) {
    switch (flag) {
    case 'm':
        *mode = value;
        break;
    case 'h':
        config->host = value;
        break;
    case 'p':
        config->port = (uint16_t)atoi(value);
        break;
    case 'c':
        config->clients = atoi(value);
        break;
    case 'n':
        config->requests = atoi(value);
        break;
    case 'P':
        config->server_pid = (pid_t)atol(value);
        break;
    case 'q':
        config->questions = value;
        break;
    case 'r':
        config->correct_percent = atoi(value);
        break;
    case 't':
        config->game_timeout_s = atoi(value);
        break;
    case 'u':
        config->prefix = value;
        break;
    default:
        return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    LoadConfig config = {.host = "127.0.0.1",
                         .port = 5500,
                         .clients = 100,
                         .requests = 50,
                         .correct_percent = 70,
                         .game_timeout_s = 900,
                         .prefix = "load"};
    const char *mode = "ping";
    for (int i = 1; i < argc; i += 2) {
        if (argv[i][0] != '-' || argv[i][1] == '\0' || argv[i][2] != '\0' || i + 1 >= argc ||
            apply_option(&config, &mode, argv[i][1], argv[i + 1]) != 0) {
            usage(argv[0]);
            return 1;
        }
    }
    if (config.clients < 1 || config.clients > 1000 || config.requests < 1 ||
        strlen(config.prefix) > 28) {
        fprintf(stderr, "Invalid client count, request count or user prefix\n");
        return 1;
    }
    for (size_t i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
        if (strcmp(scenarios[i].name, mode) == 0) {
            int failed = scenarios[i].run(&config);
            printf("status=%s\n", failed ? "FAIL" : "PASS");
            return failed ? 1 : 0;
        }
    }
    usage(argv[0]);
    return 1;
}
