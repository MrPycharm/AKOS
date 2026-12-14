#define _GNU_SOURCE
#include "proto.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int s)
{
    (void)s;
    g_stop = 1;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static char g_tag[16];
static void clog_(const char* fmt, ...)
{
    fprintf(stdout, "  [%-5s] ", g_tag);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

static const char* gname(int g)
{
    switch(g)
    {
    case G_ROCK:
        return "rock";
    case G_SCISSORS:
        return "scissors";
    case G_PAPER:
        return "paper";
    }
    return "?";
}

static int strategy = 0;
static uint32_t cycle_n = 0;
static int last_opp = -1;

static int choose_gesture(void)
{
    switch(strategy)
    {
    case 0:
        return rand() % 3;
    case 1:
        return G_ROCK;
    case 2:
        return G_PAPER;
    case 3:
        return G_SCISSORS;
    case 4:
        return (cycle_n++) % 3;
    case 5:
        if(last_opp < 0)
            return rand() % 3;
        if(last_opp == G_ROCK)
            return G_PAPER;
        if(last_opp == G_PAPER)
            return G_SCISSORS;
        return G_ROCK;
    }
    return rand() % 3;
}

struct commit
{
    uint32_t pair_id;
    int gesture;
};
static struct commit commits[16];
static int n_commits = 0;

static int commit_find(uint32_t pid)
{
    for(int i = 0; i < n_commits; i++)
        if(commits[i].pair_id == pid)
            return commits[i].gesture;
    return -1;
}
static void commit_add(uint32_t pid, int g)
{
    if(n_commits < 16)
    {
        commits[n_commits].pair_id = pid;
        commits[n_commits].gesture = g;
        n_commits++;
    }
}
static void commit_remove(uint32_t pid)
{
    for(int i = 0; i < n_commits; i++)
        if(commits[i].pair_id == pid)
        {
            commits[i] = commits[--n_commits];
            return;
        }
}

int main(int argc, char** argv)
{
    if(argc < 6)
    {
        fprintf(stderr,
                "usage: %s <ip> <port> <client_id> <name> <strategy> "
                "[move_delay_ms]\n",
                argv[0]);
        return 1;
    }
    const char* ip = argv[1];
    int port = atoi(argv[2]);
    uint32_t cid = (uint32_t)strtoul(argv[3], NULL, 10);
    const char* name = argv[4];
    const char* strat = argv[5];
    int delay_ms = argc > 6 ? atoi(argv[6]) : 200;

    snprintf(g_tag, sizeof(g_tag), "%s", name);

    if(!strcmp(strat, "random"))
        strategy = 0;
    else if(!strcmp(strat, "rock"))
        strategy = 1;
    else if(!strcmp(strat, "paper"))
        strategy = 2;
    else if(!strcmp(strat, "scissors"))
        strategy = 3;
    else if(!strcmp(strat, "cycle"))
        strategy = 4;
    else if(!strcmp(strat, "counter"))
        strategy = 5;
    else
    {
        fprintf(stderr, "unknown strategy\n");
        return 1;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if(sock < 0)
    {
        perror("socket");
        return 1;
    }

    struct sockaddr_in srv = {0};
    srv.sin_family = AF_INET;
    srv.sin_port = htons(port);
    if(inet_pton(AF_INET, ip, &srv.sin_addr) != 1)
    {
        fprintf(stderr, "bad ip\n");
        return 1;
    }

    uint32_t my_seed = 0;
    int ok = 0;
    uint64_t deadline = now_ms() + 30000;
    while(!ok && !g_stop && now_ms() < deadline)
    {
        struct msg_register m = {0};
        m.type = MSG_REGISTER;
        m.client_id = cid;
        snprintf(m.name, MAX_NAME, "%s", name);
        sendto(sock, &m, sizeof(m), 0, (struct sockaddr*)&srv, sizeof(srv));

        struct pollfd pf = {.fd = sock, .events = POLLIN};
        if(poll(&pf, 1, 500) > 0)
        {
            char buf[2048];
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            ssize_t n = recvfrom(sock, buf, sizeof(buf), 0,
                                 (struct sockaddr*)&from, &fl);
            if(n >= (ssize_t)sizeof(struct msg_reg_ack))
            {
                struct msg_reg_ack* a = (void*)buf;
                if(a->type == MSG_REG_ACK && a->client_id == cid && a->accepted)
                {
                    ok = 1;
                    my_seed = a->seed;
                }
            }
        }
    }
    if(!ok)
    {
        clog_("registration failed");
        return 1;
    }

    srand(my_seed);
    clog_("registered: id=%u seed=%u strategy=%s delay=%dms", cid, my_seed,
          strat, delay_ms);

    int pending = 0;
    uint32_t pending_pair = 0;
    uint64_t pending_deadline = 0;

    while(!g_stop)
    {
        int timeout = 100;
        if(pending)
        {
            uint64_t t = now_ms();
            timeout = (t >= pending_deadline) ? 0 : (int)(pending_deadline - t);
            if(timeout > 100)
                timeout = 100;
        }
        struct pollfd pf = {.fd = sock, .events = POLLIN};
        int r = poll(&pf, 1, timeout);

        if(r > 0)
        {
            char buf[2048];
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            ssize_t n = recvfrom(sock, buf, sizeof(buf), 0,
                                 (struct sockaddr*)&from, &fl);
            if(n < 4)
                goto check_move;
            uint32_t t = *(uint32_t*)buf;

            if(t == MSG_MATCH && n >= (ssize_t)sizeof(struct msg_match))
            {
                struct msg_match* m = (void*)buf;
                int existing = commit_find(m->pair_id);
                if(existing >= 0)
                {
                    struct msg_move mm = {0};
                    mm.type = MSG_MOVE;
                    mm.pair_id = m->pair_id;
                    mm.client_id = cid;
                    mm.gesture = existing;
                    sendto(sock, &mm, sizeof(mm), 0, (struct sockaddr*)&srv,
                           sizeof(srv));
                    clog_("resend gesture %s for #%u (retry)", gname(existing),
                          m->pair_id);
                }
                else if(!pending || pending_pair != m->pair_id)
                {
                    pending = 1;
                    pending_pair = m->pair_id;
                    pending_deadline = now_ms() + delay_ms;
                    clog_("match #%u assigned (opp id=%u), preparing move",
                          m->pair_id, m->opponent_id);
                }
            }
            else if(t == MSG_RESULT && n >= (ssize_t)sizeof(struct msg_result))
            {
                struct msg_result* m = (void*)buf;
                if(pending && pending_pair == m->pair_id)
                    pending = 0;
                commit_remove(m->pair_id);
                int my_score, opp_g, my_g;
                if(m->p1_id == cid)
                {
                    my_score = m->s1;
                    my_g = m->g1;
                    opp_g = m->g2;
                }
                else
                {
                    my_score = m->s2;
                    my_g = m->g2;
                    opp_g = m->g1;
                }
                const char* rstr =
                    (my_score == 2) ? "WIN" : (my_score == 1 ? "DRAW" : "LOSS");
                last_opp = opp_g;
                clog_("reveal #%u: me=%s opp=%s -> %s (+%d)", m->pair_id,
                      gname(my_g), gname(opp_g), rstr, my_score);
            }
            else if(t == MSG_TABLE && n >= 8)
            {
                struct msg_table* m = (void*)buf;
                if(m->is_final)
                {
                    clog_("tournament finished (%u/%u matches)",
                          m->done_matches, m->total_matches);
                }
            }
            else if(t == MSG_SHUTDOWN)
            {
                clog_("server requested shutdown");
                break;
            }
        }

    check_move:
        if(pending && now_ms() >= pending_deadline)
        {
            int g = choose_gesture();
            commit_add(pending_pair, g);
            struct msg_move mm = {0};
            mm.type = MSG_MOVE;
            mm.pair_id = pending_pair;
            mm.client_id = cid;
            mm.gesture = g;
            sendto(sock, &mm, sizeof(mm), 0, (struct sockaddr*)&srv,
                   sizeof(srv));
            clog_("committed %s for #%u", gname(g), pending_pair);
            pending = 0;
        }
    }

    clog_("exit");
    close(sock);
    return 0;
}