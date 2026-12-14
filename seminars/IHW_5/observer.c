#define _GNU_SOURCE
#include "proto.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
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

static void olog(const char* fmt, ...)
{
    fputs("  [obs]   ", stdout);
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

int main(int argc, char** argv)
{
    if(argc < 5)
    {
        fprintf(stderr, "usage: %s <ip> <port> <obs_id> <display_delay_ms>\n",
                argv[0]);
        return 1;
    }
    const char* ip = argv[1];
    int port = atoi(argv[2]);
    uint32_t oid = (uint32_t)strtoul(argv[3], NULL, 10);
    int delay_ms = atoi(argv[4]);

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
    inet_pton(AF_INET, ip, &srv.sin_addr);

    struct msg_observe m = {.type = MSG_OBSERVE, .obs_id = oid};
    sendto(sock, &m, sizeof(m), 0, (struct sockaddr*)&srv, sizeof(srv));
    olog("subscribed (obs_id=%u, display_delay=%dms)", oid, delay_ms);

    while(!g_stop)
    {
        struct pollfd pf = {.fd = sock, .events = POLLIN};
        if(poll(&pf, 1, 200) <= 0)
            continue;

        char buf[2048];
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        ssize_t n =
            recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr*)&from, &fl);
        if(n < 4)
            continue;
        uint32_t t = *(uint32_t*)buf;

        if(delay_ms > 0)
            usleep(delay_ms * 1000);

        if(t == MSG_MATCH_BC && n >= (ssize_t)sizeof(struct msg_match_bc))
        {
            struct msg_match_bc* x = (void*)buf;
            olog("pair #%u formed: %s vs %s", x->pair_id, x->p1_name,
                 x->p2_name);
        }
        else if(t == MSG_RESULT && n >= (ssize_t)sizeof(struct msg_result))
        {
            struct msg_result* x = (void*)buf;
            olog("pair #%u revealed: %u played %s vs %u played %s -> %d:%d",
                 x->pair_id, x->p1_id, gname(x->g1), x->p2_id, gname(x->g2),
                 x->s1, x->s2);
        }
        else if(t == MSG_TABLE && n >= 8)
        {
            struct msg_table* x = (void*)buf;
            print_table(stdout, "obs", x, x->is_final);
        }
        else if(t == MSG_SHUTDOWN)
        {
            olog("shutdown");
            break;
        }
    }

    olog("exit");
    close(sock);
    return 0;
}