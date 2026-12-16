#include "client.h"
#include "linebuf.h"
#include "protocol.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned positive_number(const char *text) {
    char *end;
    errno = 0;
    unsigned long number = strtoul(text, &end, 10);
    if (errno != 0 || *end != '\0' || number == 0 || number > UINT_MAX || text[0] < '0' ||
        text[0] > '9') {
        return 0;
    }
    return (unsigned)number;
}

static void clear_question(UiState *state) {
    state->has_question = 0;
    state->is_turn = 0;
    state->answer_sent = 0;
    state->timing = 0;
}

static char upper_ascii(char ch) { return ch >= 'a' && ch <= 'z' ? (char)(ch - 'a' + 'A') : ch; }

static int is_skip_word(const char *text, size_t length) {
    return length == 4 && upper_ascii(text[0]) == 'S' && upper_ascii(text[1]) == 'K' &&
           upper_ascii(text[2]) == 'I' && upper_ascii(text[3]) == 'P';
}

static void display_status(const char *line) {
    static const struct {
        const char *wire;
        const char *text;
    } responses[] = {
        {"200|RECEIVED", "Server da nhan dap an. Dang cho ket qua..."},
        {"400|BAD_REQUEST", "Lenh khong hop le."},
        {"400|UNSUPPORTED_COMMAND", "Lenh chua duoc ho tro."},
        {"401|LOGIN_REQUIRED", "Ban can dang nhap truoc."},
        {"401|WRONG_CREDENTIAL", "Ten dang nhap hoac mat khau khong dung."},
        {"403|NOT_HOST", "Chi chu phong moi duoc bat dau."},
        {"403|NOT_MAIN", "Chi nguoi choi chinh moi duoc dung SKIP."},
        {"403|NO_SKIP_LEFT", "Ban da dung het 2 lan SKIP."},
        {"403|NOT_ALLOWED", "Ban khong duoc tra loi cau hoi nay."},
        {"408|TIMEOUT", "Da het thoi gian tra loi."},
        {"409|ALREADY_ANSWERED", "Ban da gui dap an hoac SKIP cho cau hoi nay."},
        {"409|STALE_QUESTION", "Ma cau hoi da cu hoac khong dung."},
        {"409|USER_EXISTS", "Tai khoan da ton tai."},
        {"409|ALREADY_LOGGED_IN", "Tai khoan hoac ket noi nay da dang nhap."},
        {"409|GAME_RUNNING", "Tran dau dang dien ra."},
        {"412|NOT_ENOUGH_PLAYERS", "Can it nhat 2 nguoi de bat dau."},
        {"500|STORAGE_ERROR", "Server gap loi luu tru."},
        {"503|NO_QUESTIONS", "Server chua co bo cau hoi."},
    };
    for (size_t i = 0; i < sizeof(responses) / sizeof(responses[0]); ++i) {
        if (strcmp(line, responses[i].wire) == 0) {
            puts(responses[i].text);
            return;
        }
    }
}

static void display_event(const ProtocolMessage *message) {
    const char *event = message->fields[0];
    if (strcmp(event, "SCOREBOARD_BEGIN") == 0 && message->count == 2) {
        printf("Bang diem (qid %s)\n", message->fields[1]);
        puts("Nguoi choi                       Diem   Trang thai");
    } else if (strcmp(event, "SCORE") == 0 && message->count == 4) {
        printf("%-32s %5s   %s\n", message->fields[1], message->fields[2], message->fields[3]);
    } else if (strcmp(event, "GAME_OVER") == 0 && message->count >= 2) {
        if (strcmp(message->fields[1], "WINNER") == 0 && message->count == 4) {
            printf("Ket thuc van. Nguoi thang: %s, diem: %s\n", message->fields[2],
                   message->fields[3]);
        } else {
            printf("Ket thuc van: %s\n", message->fields[1]);
        }
        puts("Co the START lai khi phong du nguoi.");
    } else if (strcmp(event, "TURN_RESULT") == 0 && message->count == 4) {
        printf("Dap an dung: %s. Ket qua: %s. Diem cua ban: %s\n", message->fields[1],
               message->fields[2], message->fields[3]);
    } else if (strcmp(event, "ROLE") == 0) {
        if (message->count == 2 && strcmp(message->fields[1], "MAIN") == 0) {
            puts("Ban la nguoi choi chinh.");
        } else if (message->count == 3 && strcmp(message->fields[1], "SUB") == 0) {
            printf("Ban la nguoi choi phu. Nguoi choi chinh: %s.\n", message->fields[2]);
        }
    } else if (strcmp(event, "ELIMINATED") == 0 && message->count == 2) {
        if (strcmp(message->fields[1], "TIMEOUT") == 0) {
            puts("Ban da bi loai: het thoi gian.");
        } else {
            puts("Ban da bi loai: tra loi sai.");
        }
    }
}

void ui_help(void) {
    puts("Dau truong tri thuc");
    puts("Dang ky       REGISTER|ten|mat_khau");
    puts("Dang nhap     LOGIN|ten|mat_khau");
    puts("Vao phong     JOIN");
    puts("Roi phong     LEAVE");
    puts("Bat dau       START  (host, it nhat 2 nguoi)");
    puts("Tra loi       A, B, C, D (hoac ANSWER|qid|A)");
    puts("Bo qua        SKIP (hoac SKIP|qid, chi MAIN, toi da 2 lan)");
    puts("Dang xuat     LOGOUT");
    puts("Thoat         Ctrl+D");
    puts("PLAYERS hien danh sach phong cho. Host la nguoi JOIN som nhat con trong phong.");
    puts("Chay client voi -r de chi xem cac dong giao thuc goc.");
    fflush(stdout);
}

void ui_message(const char *line) {
    puts(line);
    fflush(stdout);
}

void ui_receive(UiState *state, const char *line, int64_t now_ms) {
    puts(line);
    if (strcmp(line, "200|RECEIVED") == 0) {
        state->timing = 0;
    } else if (strcmp(line, "403|NOT_MAIN") == 0 || strcmp(line, "403|NO_SKIP_LEFT") == 0) {
        state->answer_sent = 0;
    }
    if (strlen(line) < LINEBUF_MAX) {
        char copy[LINEBUF_MAX];
        memcpy(copy, line, strlen(line) + 1);
        ProtocolMessage message;
        if (protocol_parse(copy, &message) == 0) {
            const char *event = message.fields[0];
            if (strcmp(event, "QUESTION") == 0 && message.count == 9 &&
                (strcmp(message.fields[2], "QUALIFY") == 0 ||
                 strcmp(message.fields[2], "TURN") == 0)) {
                unsigned qid = positive_number(message.fields[1]);
                unsigned seconds = positive_number(message.fields[3]);
                if (qid > 0 && seconds > 0 && seconds <= 60) {
                    if (!state->has_question || state->qid != qid) {
                        state->answer_sent = 0;
                    }
                    state->qid = qid;
                    state->has_question = 1;
                    state->is_turn = strcmp(message.fields[2], "TURN") == 0;
                    state->deadline_ms = now_ms + (int64_t)seconds * 1000;
                    state->timing = 1;
                    state->last_remaining = -1;
                    if (!state->raw) {
                        printf("Cau hoi %s (%s, %s giay)\n%s\n", message.fields[1],
                               message.fields[2], message.fields[3], message.fields[4]);
                        printf("A) %s   B) %s   C) %s   D) %s\n", message.fields[5],
                               message.fields[6], message.fields[7], message.fields[8]);
                        if (state->is_turn) {
                            printf("Nhap A/B/C/D hoac SKIP (lenh day du: ANSWER|%s|A, SKIP|%s)\n",
                                   message.fields[1], message.fields[1]);
                        } else {
                            printf("Nhap A/B/C/D (lenh day du: ANSWER|%s|A)\n", message.fields[1]);
                        }
                    }
                }
            } else {
                if (strcmp(event, "TURN_RESULT") == 0 || strcmp(event, "ELIMINATED") == 0 ||
                    strcmp(event, "GAME_OVER") == 0 || strcmp(event, "ROLE") == 0) {
                    clear_question(state);
                }
                if (!state->raw) {
                    display_event(&message);
                    display_status(line);
                }
            }
        }
    }
    fflush(stdout);
}

int ui_prepare(UiState *state, const char *line, char *output, size_t capacity, FILE *feedback) {
    size_t length = strlen(line);
    const char *start = line;
    while (*start == ' ' || *start == '\t') {
        ++start;
    }
    size_t trimmed = strlen(start);
    while (trimmed > 0 && (start[trimmed - 1] == ' ' || start[trimmed - 1] == '\t')) {
        --trimmed;
    }
    char letter = upper_ascii(start[0]);
    if (trimmed == 1 && letter >= 'A' && letter <= 'Z') {
        const char *error = NULL;
        if (letter > 'D') {
            error = "Chi chon A, B, C, D hoac nhap SKIP.";
        } else if (!state->has_question) {
            error = "Chua co cau hoi de tra loi.";
        } else if (state->answer_sent) {
            error = "Ban da gui dap an cho cau hoi nay. Hay cho ket qua.";
        }
        if (error != NULL) {
            fprintf(feedback, "%s\n", error);
            fflush(feedback);
            return 0;
        }
        char id[16];
        snprintf(id, sizeof(id), "%u", state->qid);
        char choice[] = {letter, '\0'};
        const char *fields[] = {"ANSWER", id, choice};
        int result = protocol_format(output, capacity, fields, 3);
        if (result >= 0) {
            state->answer_sent = 1;
        }
        return result;
    }
    if (is_skip_word(start, trimmed)) {
        const char *error = NULL;
        if (!state->has_question) {
            error = "Chua co cau hoi de bo qua.";
        } else if (!state->is_turn) {
            error = "Chi duoc SKIP trong luot choi chinh (TURN).";
        } else if (state->answer_sent) {
            error = "Ban da gui lenh cho cau hoi nay. Hay cho ket qua.";
        }
        if (error != NULL) {
            fprintf(feedback, "%s\n", error);
            fflush(feedback);
            return 0;
        }
        char id[16];
        snprintf(id, sizeof(id), "%u", state->qid);
        const char *fields[] = {"SKIP", id};
        int result = protocol_format(output, capacity, fields, 2);
        if (result >= 0) {
            state->answer_sent = 1;
        }
        return result;
    }
    if (length >= LINEBUF_MAX || capacity < length + 2) {
        return -1;
    }
    memcpy(output, line, length);
    output[length] = '\n';
    output[length + 1] = '\0';
    if (strcmp(line, "LEAVE") == 0 || strcmp(line, "LOGOUT") == 0) {
        clear_question(state);
    } else if (state->has_question) {
        char copy[LINEBUF_MAX];
        memcpy(copy, line, length + 1);
        ProtocolMessage message;
        if (protocol_parse(copy, &message) == 0 && message.count >= 2 &&
            positive_number(message.fields[1]) == state->qid) {
            if ((message.count == 3 && strcmp(message.fields[0], "ANSWER") == 0 &&
                 message.fields[2][0] >= 'A' && message.fields[2][0] <= 'D' &&
                 message.fields[2][1] == '\0') ||
                (message.count == 2 && strcmp(message.fields[0], "SKIP") == 0)) {
                state->answer_sent = 1;
            }
        }
    }
    return (int)(length + 1);
}

int ui_remaining(const UiState *state, int64_t now_ms) {
    if (!state->timing) {
        return -1;
    }
    int64_t remaining = state->deadline_ms - now_ms;
    return remaining > 0 ? (int)((remaining + 999) / 1000) : 0;
}

void ui_tick(UiState *state, int64_t now_ms, FILE *output) {
    int remaining = ui_remaining(state, now_ms);
    if (remaining >= 0 && remaining != state->last_remaining) {
        if (output != NULL) {
            fprintf(output, "\rCon lai %d giay (qid %u)   %s", remaining, state->qid,
                    remaining == 0 ? "\n" : "");
            fflush(output);
        }
        state->last_remaining = remaining;
    }
}
