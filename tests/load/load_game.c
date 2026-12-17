/* Kich ban L3: N client cung choi tron mot van. Do do tre broadcast
 * QUESTION, do lech giua cac client va kiem tra moi client nhan cung
 * mot ket qua va bang diem cuoi. */
#include "load_common.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_BROADCASTS 128
#define MAX_BANK 1000

typedef struct {
    char *text[MAX_BANK];
    char answer[MAX_BANK];
    size_t count;
} Bank;

typedef struct {
    const LoadConfig *config;
    pthread_barrier_t barrier;
    pthread_mutex_t lock;
    Bank bank;
    unsigned base_qid;
    double start_ms;
    double *received;
} Shared;

typedef struct {
    Shared *shared;
    int index;
    int game_over;
    int eliminated;
    int unexpected;
    int answers;
    double finished_ms;
    unsigned long scoreboard;
    char result[128];
} Player;

static void load_bank(Bank *bank, const char *path) {
    FILE *file = path != NULL ? fopen(path, "r") : NULL;
    char line[LOAD_LINE_CAPACITY];
    while (file != NULL && bank->count < MAX_BANK && fgets(line, sizeof(line), file) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        char *bar = strchr(line, '|');
        char *last = strrchr(line, '|');
        if (bar == NULL || last == NULL || last[1] < 'A' || last[1] > 'D') {
            continue;
        }
        *bar = '\0';
        bank->text[bank->count] = strdup(line);
        bank->answer[bank->count++] = last[1];
    }
    if (file != NULL) {
        fclose(file);
    }
}

static char choose_answer(const Shared *shared, const char *text, unsigned *seed) {
    char correct = 0;
    for (size_t i = 0; i < shared->bank.count && correct == 0; i++) {
        if (strcmp(shared->bank.text[i], text) == 0) {
            correct = shared->bank.answer[i];
        }
    }
    int roll = (int)(rand_r(seed) % 100);
    if (correct != 0 && roll < shared->config->correct_percent) {
        return correct;
    }
    char wrong = (char)('A' + rand_r(seed) % 4);
    return correct != 0 && wrong == correct ? (char)('A' + (wrong - 'A' + 1) % 4) : wrong;
}

static void record_question(Player *player, unsigned qid) {
    Shared *shared = player->shared;
    double now = load_now_ms();
    pthread_mutex_lock(&shared->lock);
    if (shared->base_qid == 0) {
        shared->base_qid = qid;
    }
    unsigned slot = qid - shared->base_qid;
    if (qid >= shared->base_qid && slot < MAX_BROADCASTS) {
        shared->received[slot * (unsigned)shared->config->clients + (unsigned)player->index] = now;
    }
    pthread_mutex_unlock(&shared->lock);
}

static unsigned long hash_line(unsigned long hash, const char *line) {
    for (const char *p = line; *p != '\0'; p++) {
        hash = hash * 33u + (unsigned char)*p;
    }
    return hash * 33u + '\n';
}

static void on_question(Player *player, int fd, char *line, unsigned *seed) {
    char *fields[9];
    size_t count = 0;
    char *state = NULL;
    for (char *token = strtok_r(line, "|", &state); token != NULL && count < 9;
         token = strtok_r(NULL, "|", &state)) {
        fields[count++] = token;
    }
    if (count != 9) {
        player->unexpected++;
        return;
    }
    unsigned qid = (unsigned)strtoul(fields[1], NULL, 10);
    record_question(player, qid);
    char command[64];
    snprintf(command, sizeof(command), "ANSWER|%u|%c\n", qid,
             choose_answer(player->shared, fields[4], seed));
    player->answers++;
    if (load_send_line(fd, command) != 0) {
        player->unexpected++;
    }
}

static void play(Player *player, int fd, LineReader *reader) {
    char line[LOAD_LINE_CAPACITY];
    unsigned seed = 1000u + (unsigned)player->index;
    unsigned long board = 5381;
    double deadline = load_now_ms() + player->shared->config->game_timeout_s * 1000.0;
    while (!player->game_over && load_now_ms() < deadline) {
        if (load_read_line(reader, line, sizeof(line), 1000) == -1) {
            break;
        }
        if (load_starts_with(line, "QUESTION|")) {
            on_question(player, fd, line, &seed);
        } else if (load_starts_with(line, "SCOREBOARD_BEGIN|")) {
            board = 5381;
        } else if (load_starts_with(line, "SCORE|")) {
            board = hash_line(board, line);
        } else if (load_starts_with(line, "SCOREBOARD_END|")) {
            player->scoreboard = board;
        } else if (load_starts_with(line, "ELIMINATED|")) {
            player->eliminated = 1;
        } else if (load_starts_with(line, "GAME_OVER|")) {
            player->game_over = 1;
            player->finished_ms = load_now_ms();
            snprintf(player->result, sizeof(player->result), "%.120s", line);
        } else if (line[0] >= '0' && line[0] <= '9' && !load_starts_with(line, "200|")) {
            player->unexpected++;
        }
    }
}

static void *player_main(void *argument) {
    Player *player = argument;
    Shared *shared = player->shared;
    char user[LOAD_USER_CAPACITY], reply[LOAD_LINE_CAPACITY];
    LineReader reader;
    load_username(user, sizeof(user), shared->config, player->index);
    int fd = load_connect(shared->config);
    load_reader_init(&reader, fd);
    int ready = fd >= 0 && load_login(&reader, user, NULL, NULL) == 0;
    if (ready && player->index == 0) {
        ready = load_request(&reader, "JOIN\n", reply, sizeof(reply), 10000) == 0;
    }
    pthread_barrier_wait(&shared->barrier);
    if (ready && player->index != 0) {
        ready = load_request(&reader, "JOIN\n", reply, sizeof(reply), 10000) == 0;
    }
    pthread_barrier_wait(&shared->barrier);
    if (ready && player->index == 0) {
        shared->start_ms = load_now_ms();
        ready = load_send_line(fd, "START\n") == 0;
    }
    if (ready) {
        play(player, fd, &reader);
    }
    if (fd >= 0) {
        load_send_line(fd, "LOGOUT\n");
        close(fd);
    }
    return NULL;
}

static void report_broadcasts(const Shared *shared, int clients) {
    Samples first = {calloc((size_t)clients, sizeof(double)), 0};
    double worst_spread = 0.0;
    int broadcasts = 0;
    for (int q = 0; q < MAX_BROADCASTS; q++) {
        double low = 0.0, high = 0.0;
        for (int c = 0; c < clients; c++) {
            double at = shared->received[q * clients + c];
            if (at > 0.0) {
                low = low == 0.0 || at < low ? at : low;
                high = at > high ? at : high;
                if (q == 0 && first.values != NULL) {
                    first.values[first.count++] = at - shared->start_ms;
                }
            }
        }
        if (high > 0.0) {
            broadcasts++;
            worst_spread = high - low > worst_spread ? high - low : worst_spread;
        }
    }
    printf("question_broadcasts=%d worst_spread_ms=%.3f\n", broadcasts, worst_spread);
    load_print_samples("start_to_first_question_ms", &first);
    free(first.values);
}

static int summarize(const Shared *shared, const Player *players, int clients) {
    int over = 0, mismatched = 0, unexpected = 0, answers = 0, eliminated = 0;
    double finished = 0.0;
    for (int i = 0; i < clients; i++) {
        over += players[i].game_over;
        unexpected += players[i].unexpected;
        answers += players[i].answers;
        eliminated += players[i].eliminated;
        finished = players[i].finished_ms > finished ? players[i].finished_ms : finished;
        mismatched += players[i].game_over && (strcmp(players[i].result, players[0].result) != 0 ||
                                               players[i].scoreboard != players[0].scoreboard);
    }
    report_broadcasts(shared, clients);
    printf("scenario=game players=%d game_over_received=%d consistent_results=%d "
           "answers_sent=%d eliminated=%d unexpected_replies=%d duration_ms=%.1f\n",
           clients, over, over - mismatched, answers, eliminated, unexpected,
           finished - shared->start_ms);
    printf("result=%s\n", players[0].result);
    return !(over == clients && mismatched == 0 && unexpected == 0);
}

int load_run_game(const LoadConfig *config) {
    Shared *shared = calloc(1, sizeof(Shared));
    Player *players = calloc((size_t)config->clients, sizeof(Player));
    pthread_t *threads = calloc((size_t)config->clients, sizeof(pthread_t));
    if (shared == NULL || players == NULL || threads == NULL) {
        return 1;
    }
    shared->config = config;
    shared->received = calloc((size_t)MAX_BROADCASTS * (size_t)config->clients, sizeof(double));
    load_bank(&shared->bank, config->questions);
    pthread_mutex_init(&shared->lock, NULL);
    pthread_barrier_init(&shared->barrier, NULL, (unsigned)config->clients);
    for (int i = 0; i < config->clients; i++) {
        players[i] = (Player){.shared = shared, .index = i};
        if (pthread_create(&threads[i], NULL, player_main, &players[i]) != 0) {
            return 1;
        }
    }
    for (int i = 0; i < config->clients; i++) {
        pthread_join(threads[i], NULL);
    }
    int failed = summarize(shared, players, config->clients);
    for (size_t i = 0; i < shared->bank.count; i++) {
        free(shared->bank.text[i]);
    }
    pthread_barrier_destroy(&shared->barrier);
    pthread_mutex_destroy(&shared->lock);
    free(shared->received);
    free(threads);
    free(players);
    free(shared);
    return failed;
}
