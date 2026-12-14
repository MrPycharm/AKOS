#ifndef PROTO_H
#define PROTO_H

#include <stdint.h>
#include <stdio.h>

enum msg_type
{
    MSG_REGISTER = 1,
    MSG_REG_ACK,
    MSG_OBSERVE,
    MSG_OBS_ACK,
    MSG_MATCH,
    MSG_MOVE,
    MSG_RESULT,
    MSG_TABLE,
    MSG_MATCH_BC,
    MSG_SHUTDOWN
};

enum gesture
{
    G_ROCK = 0,
    G_SCISSORS = 1,
    G_PAPER = 2
};

#define MAX_NAME 32
#define MAX_CLIENTS 16
#define MAX_OBSERVERS 8

struct msg_register
{
    uint32_t type;
    uint32_t client_id;
    char name[MAX_NAME];
};

struct msg_reg_ack
{
    uint32_t type;
    uint32_t client_id;
    uint32_t accepted;
    uint32_t seed;
};

struct msg_observe
{
    uint32_t type;
    uint32_t obs_id;
};

struct msg_obs_ack
{
    uint32_t type;
    uint32_t obs_id;
    uint32_t accepted;
};

struct msg_match
{
    uint32_t type;
    uint32_t pair_id;
    uint32_t opponent_id;
    uint32_t round;
};

struct msg_match_bc
{
    uint32_t type;
    uint32_t pair_id;
    uint32_t p1_id, p2_id;
    char p1_name[MAX_NAME];
    char p2_name[MAX_NAME];
};

struct msg_move
{
    uint32_t type;
    uint32_t pair_id;
    uint32_t client_id;
    uint32_t gesture;
};

struct msg_result
{
    uint32_t type;
    uint32_t pair_id;
    uint32_t p1_id, p2_id;
    uint32_t g1, g2;
    uint32_t s1, s2;
};

struct score_entry
{
    uint32_t id;
    uint32_t score;
    uint32_t wins;
    char name[MAX_NAME];
};

struct msg_table
{
    uint32_t type;
    uint32_t is_final;
    uint32_t done_matches;
    uint32_t total_matches;
    uint32_t n_clients;
    struct score_entry scores[MAX_CLIENTS];
};

struct msg_shutdown
{
    uint32_t type;
};

static inline void print_table(FILE* out, const char* tag,
                               const struct msg_table* t, int sort_it)
{
    struct score_entry tmp[MAX_CLIENTS];
    uint32_t n = t->n_clients;
    for(uint32_t i = 0; i < n; i++)
        tmp[i] = t->scores[i];

    if(sort_it)
    {
        for(uint32_t i = 0; i < n; i++)
            for(uint32_t j = i + 1; j < n; j++)
                if(tmp[j].score > tmp[i].score ||
                   (tmp[j].score == tmp[i].score &&
                    tmp[j].wins > tmp[i].wins) ||
                   (tmp[j].score == tmp[i].score &&
                    tmp[j].wins == tmp[i].wins && tmp[j].id < tmp[i].id))
                {
                    struct score_entry x = tmp[i];
                    tmp[i] = tmp[j];
                    tmp[j] = x;
                }
    }

    fprintf(out, "  [%-5s] %s table (%u/%u)\n", tag,
            t->is_final ? "FINAL" : "current", t->done_matches,
            t->total_matches);
    fprintf(out, "  [%-5s]   %-3s %-10s %4s %5s\n", tag, "#", "player", "pts",
            "wins");
    fprintf(out, "  [%-5s]   %-3s %-10s %4s %5s\n", tag, "---", "----------",
            "----", "-----");
    for(uint32_t i = 0; i < n; i++)
        fprintf(out, "  [%-5s]   %-3u %-10s %4u %5u\n", tag, i + 1, tmp[i].name,
                tmp[i].score, tmp[i].wins);
    fflush(out);
}

#endif