#ifndef DTTT_CLIENT_H
#define DTTT_CLIENT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    unsigned qid;
    int64_t deadline_ms;
    int timing;
    int last_remaining;
    int has_question;
    int is_turn;
    int answer_sent;
    int raw;
} UiState;

int client_run(const char *host, const char *port, int raw);
void ui_help(void);
void ui_message(const char *line);
void ui_receive(UiState *state, const char *line, int64_t now_ms);
/* Return the wire length including LF, 0 for local feedback, or -1 if too large. */
int ui_prepare(UiState *state, const char *line, char *output, size_t capacity, FILE *feedback);
int ui_remaining(const UiState *state, int64_t now_ms);
void ui_tick(UiState *state, int64_t now_ms, FILE *output);

#endif
