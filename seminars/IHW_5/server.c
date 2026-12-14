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
static void on_sig(int s) {
  (void)s;
  g_stop = 1;
}

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void srv_log(const char *fmt, ...) {
  fputs("  [coord] ", stdout);
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stdout, fmt, ap);
  va_end(ap);
  fputc('\n', stdout);
  fflush(stdout);
}

static const char *gname(int g) {
  switch (g) {
  case G_ROCK:
    return "rock";
  case G_SCISSORS:
    return "scissors";
  case G_PAPER:
    return "paper";
  }
  return "?";
}

static int decide(int g1, int g2) {
  if (g1 == g2)
    return 0;
  if ((g1 == G_ROCK && g2 == G_SCISSORS) ||
      (g1 == G_SCISSORS && g2 == G_PAPER) || (g1 == G_PAPER && g2 == G_ROCK))
    return 1;
  return 2;
}

struct client_slot {
  int used;
  uint32_t id;
  struct sockaddr_in addr;
  char name[MAX_NAME];
  uint32_t score, wins, draws, losses;
  int busy;
};

struct pair_slot {
  int a, b;
  int played;
  uint32_t pair_id;
};

struct active_slot {
  int used;
  uint32_t pair_id;
  int pair_idx;
  int a_idx, b_idx;
  int move_a, move_b;
  uint64_t deadline;
  int attempts;
};

#define MAX_PAIRS 128
#define MAX_ACTIVE 16

static struct client_slot clients[MAX_CLIENTS];
static int n_reg = 0, n_expect = 0;
static struct sockaddr_in observers[MAX_OBSERVERS];
static int n_obs = 0;
static struct pair_slot pairs[MAX_PAIRS];
static int n_pairs = 0;
static struct active_slot active[MAX_ACTIVE];
static int n_active = 0;
static uint32_t next_pair_id = 1;
static int matches_done = 0;
static uint32_t base_seed = 1;
static int move_timeout_ms = 3000;
static int udp_sock = -1;

static void send_raw(struct sockaddr_in *a, void *msg, size_t len) {
  sendto(udp_sock, msg, len, 0, (struct sockaddr *)a, sizeof(*a));
}
static void to_client(int idx, void *m, size_t l) {
  send_raw(&clients[idx].addr, m, l);
}
static void to_observers(void *m, size_t l) {
  for (int i = 0; i < n_obs; i++)
    send_raw(&observers[i], m, l);
}
static void to_all(void *m, size_t l) {
  for (int i = 0; i < n_reg; i++)
    to_client(i, m, l);
  to_observers(m, l);
}

static void send_table(int is_final) {
  struct msg_table t;
  memset(&t, 0, sizeof(t));
  t.type = MSG_TABLE;
  t.is_final = is_final;
  t.done_matches = matches_done;
  t.total_matches = n_pairs;
  t.n_clients = n_reg;
  for (int i = 0; i < n_reg; i++) {
    t.scores[i].id = clients[i].id;
    t.scores[i].score = clients[i].score;
    t.scores[i].wins = clients[i].wins;
    snprintf(t.scores[i].name, MAX_NAME, "%s", clients[i].name);
  }
  to_all(&t, sizeof(t));
}

static void resolve_match(int slot, int ga, int gb) {
  int ai = active[slot].a_idx, bi = active[slot].b_idx;
  int res = decide(ga, gb);
  int sa = (res == 1) ? 2 : (res == 0 ? 1 : 0);
  int sb = (res == 2) ? 2 : (res == 0 ? 1 : 0);

  clients[ai].score += sa;
  clients[bi].score += sb;
  if (sa == 2)
    clients[ai].wins++;
  else if (sa == 1)
    clients[ai].draws++;
  else
    clients[ai].losses++;
  if (sb == 2)
    clients[bi].wins++;
  else if (sb == 1)
    clients[bi].draws++;
  else
    clients[bi].losses++;
  clients[ai].busy = 0;
  clients[bi].busy = 0;

  pairs[active[slot].pair_idx].played = 1;
  matches_done++;

  const char *winner = (res == 1)   ? clients[ai].name
                       : (res == 2) ? clients[bi].name
                                    : "draw";
  srv_log("pair #%u done: %s(%s) vs %s(%s) -> %s (%d-%d)", active[slot].pair_id,
          clients[ai].name, gname(ga), clients[bi].name, gname(gb), winner, sa,
          sb);

  struct msg_result rm;
  memset(&rm, 0, sizeof(rm));
  rm.type = MSG_RESULT;
  rm.pair_id = active[slot].pair_id;
  rm.p1_id = clients[ai].id;
  rm.p2_id = clients[bi].id;
  rm.g1 = ga;
  rm.g2 = gb;
  rm.s1 = sa;
  rm.s2 = sb;
  to_all(&rm, sizeof(rm));

  send_table(0);

  active[slot].used = 0;
  n_active--;
}

static int register_client(struct msg_register *m, struct sockaddr_in *from) {
  for (int i = 0; i < n_reg; i++) {
    if (clients[i].id == m->client_id) {
      clients[i].addr = *from;
      struct msg_reg_ack a = {0};
      a.type = MSG_REG_ACK;
      a.client_id = m->client_id;
      a.accepted = 1;
      a.seed = base_seed + m->client_id;
      send_raw(from, &a, sizeof(a));
      return 1;
    }
  }
  if (n_reg >= n_expect) {
    struct msg_reg_ack a = {0};
    a.type = MSG_REG_ACK;
    a.client_id = m->client_id;
    a.accepted = 0;
    send_raw(from, &a, sizeof(a));
    return 0;
  }
  int idx = n_reg++;
  memset(&clients[idx], 0, sizeof(clients[idx]));
  clients[idx].used = 1;
  clients[idx].id = m->client_id;
  clients[idx].addr = *from;
  snprintf(clients[idx].name, MAX_NAME, "%s", m->name);

  struct msg_reg_ack a = {0};
  a.type = MSG_REG_ACK;
  a.client_id = m->client_id;
  a.accepted = 1;
  a.seed = base_seed + m->client_id;
  send_raw(from, &a, sizeof(a));

  srv_log("registered id=%u name=%s from %s:%u (%d/%d)", m->client_id, m->name,
          inet_ntoa(from->sin_addr), ntohs(from->sin_port), n_reg, n_expect);
  return 1;
}

static void register_observer(struct sockaddr_in *from) {
  for (int i = 0; i < n_obs; i++)
    if (memcmp(&observers[i], from, sizeof(*from)) == 0)
      return;
  if (n_obs < MAX_OBSERVERS) {
    observers[n_obs++] = *from;
    srv_log("observer attached: %s:%u", inet_ntoa(from->sin_addr),
            ntohs(from->sin_port));
  }
}

static void sort_clients_by_id(void) {
  for (int i = 0; i < n_reg; i++)
    for (int j = i + 1; j < n_reg; j++)
      if (clients[j].id < clients[i].id) {
        struct client_slot t = clients[i];
        clients[i] = clients[j];
        clients[j] = t;
      }
}

int main(int argc, char **argv) {
  if (argc < 6) {
    fprintf(stderr,
            "usage: %s <port> <n_clients> <max_parallel> <seed> "
            "<move_timeout_ms>\n",
            argv[0]);
    return 1;
  }
  int port = atoi(argv[1]);
  n_expect = atoi(argv[2]);
  int max_parallel = atoi(argv[3]);
  base_seed = (uint32_t)strtoul(argv[4], NULL, 10);
  move_timeout_ms = atoi(argv[5]);

  if (n_expect < 2 || n_expect > MAX_CLIENTS) {
    fprintf(stderr, "n_clients 2..%d\n", MAX_CLIENTS);
    return 1;
  }
  if (max_parallel < 1)
    max_parallel = 1;
  if (max_parallel > MAX_ACTIVE)
    max_parallel = MAX_ACTIVE;

  srand(base_seed ^ 0x5A5A5A5A);

  signal(SIGINT, on_sig);
  signal(SIGTERM, on_sig);

  udp_sock = socket(AF_INET, SOCK_DGRAM, 0);
  if (udp_sock < 0) {
    perror("socket");
    return 1;
  }

  int one = 1;
  setsockopt(udp_sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  struct sockaddr_in sa = {0};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(port);
  sa.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(udp_sock, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
    perror("bind");
    return 1;
  }

  srv_log("listening on :%d, expect=%d, max_parallel=%d, seed=%u, timeout=%dms",
          port, n_expect, max_parallel, base_seed, move_timeout_ms);
  uint64_t reg_deadline = now_ms() + 60000;
  while (n_reg < n_expect && !g_stop && now_ms() < reg_deadline) {
    struct pollfd pf = {.fd = udp_sock, .events = POLLIN};
    if (poll(&pf, 1, 100) <= 0)
      continue;
    char buf[2048];
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    ssize_t n =
        recvfrom(udp_sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
    if (n < 4)
      continue;
    uint32_t t = *(uint32_t *)buf;
    if (t == MSG_REGISTER && n >= (ssize_t)sizeof(struct msg_register))
      register_client((void *)buf, &from);
    else if (t == MSG_OBSERVE) {
      register_observer(&from);
      struct msg_obs_ack a = {0};
      a.type = MSG_OBS_ACK;
      a.accepted = 1;
      send_raw(&from, &a, sizeof(a));
    }
  }
  if (n_reg < 2) {
    srv_log("only %d clients registered — abort", n_reg);
    return 1;
  }

  sort_clients_by_id();
  for (int i = 0; i < n_reg; i++)
    for (int j = i + 1; j < n_reg; j++) {
      pairs[n_pairs].a = i;
      pairs[n_pairs].b = j;
      pairs[n_pairs].played = 0;
      pairs[n_pairs].pair_id = 0;
      n_pairs++;
    }
  srv_log("schedule: %d pairs", n_pairs);
  send_table(0);

  while (!g_stop) {
    struct pollfd pf = {.fd = udp_sock, .events = POLLIN};
    if (poll(&pf, 1, 50) > 0) {
      char buf[2048];
      struct sockaddr_in from;
      socklen_t fl = sizeof(from);
      ssize_t n = recvfrom(udp_sock, buf, sizeof(buf), 0,
                           (struct sockaddr *)&from, &fl);
      if (n < 4)
        continue;
      uint32_t t = *(uint32_t *)buf;

      if (t == MSG_MOVE && n >= (ssize_t)sizeof(struct msg_move)) {
        struct msg_move *mm = (void *)buf;
        for (int i = 0; i < MAX_ACTIVE; i++) {
          if (!active[i].used || active[i].pair_id != mm->pair_id)
            continue;
          if (mm->client_id == clients[active[i].a_idx].id &&
              active[i].move_a < 0)
            active[i].move_a = mm->gesture;
          else if (mm->client_id == clients[active[i].b_idx].id &&
                   active[i].move_b < 0)
            active[i].move_b = mm->gesture;
          break;
        }
      } else if (t == MSG_REGISTER &&
                 n >= (ssize_t)sizeof(struct msg_register)) {
        register_client((void *)buf, &from);
      } else if (t == MSG_OBSERVE) {
        register_observer(&from);
        struct msg_obs_ack a = {0};
        a.type = MSG_OBS_ACK;
        a.accepted = 1;
        send_raw(&from, &a, sizeof(a));
      }
    }

    uint64_t tnow = now_ms();
    int best_slot = -1;
    uint32_t best_pid = 0;
    for (int i = 0; i < MAX_ACTIVE; i++) {
      if (!active[i].used)
        continue;
      if (active[i].move_a < 0 || active[i].move_b < 0)
        continue;
      if (best_slot < 0 || active[i].pair_id < best_pid) {
        best_slot = i;
        best_pid = active[i].pair_id;
      }
    }
    if (best_slot >= 0)
      resolve_match(best_slot, active[best_slot].move_a,
                    active[best_slot].move_b);

    for (int i = 0; i < MAX_ACTIVE; i++) {
      if (!active[i].used || tnow <= active[i].deadline)
        continue;
      active[i].attempts++;

      if (active[i].attempts > 15) {
        srv_log("pair #%u: timeout after %d attempts — random fallback",
                active[i].pair_id, active[i].attempts);
        if (active[i].move_a < 0)
          active[i].move_a = rand() % 3;
        if (active[i].move_b < 0)
          active[i].move_b = rand() % 3;
        resolve_match(i, active[i].move_a, active[i].move_b);
        continue;
      }
      struct msg_match mm = {0};
      mm.type = MSG_MATCH;
      mm.pair_id = active[i].pair_id;
      mm.round = active[i].attempts;
      if (active[i].move_a < 0) {
        mm.opponent_id = clients[active[i].b_idx].id;
        to_client(active[i].a_idx, &mm, sizeof(mm));
      }
      if (active[i].move_b < 0) {
        mm.opponent_id = clients[active[i].a_idx].id;
        to_client(active[i].b_idx, &mm, sizeof(mm));
      }
      active[i].deadline = tnow + move_timeout_ms;
    }

    for (int p = 0; p < n_pairs && n_active < max_parallel; p++) {
      if (pairs[p].played || pairs[p].pair_id != 0)
        continue;
      if (clients[pairs[p].a].busy || clients[pairs[p].b].busy)
        continue;

      int slot = -1;
      for (int i = 0; i < MAX_ACTIVE; i++)
        if (!active[i].used) {
          slot = i;
          break;
        }
      if (slot < 0)
        break;

      uint32_t pid = next_pair_id++;
      pairs[p].pair_id = pid;
      active[slot].used = 1;
      active[slot].pair_id = pid;
      active[slot].pair_idx = p;
      active[slot].a_idx = pairs[p].a;
      active[slot].b_idx = pairs[p].b;
      active[slot].move_a = -1;
      active[slot].move_b = -1;
      active[slot].attempts = 0;
      active[slot].deadline = tnow + move_timeout_ms;
      n_active++;

      clients[pairs[p].a].busy = 1;
      clients[pairs[p].b].busy = 1;

      struct msg_match m1 = {0};
      m1.type = MSG_MATCH;
      m1.pair_id = pid;
      m1.opponent_id = clients[pairs[p].b].id;
      to_client(pairs[p].a, &m1, sizeof(m1));
      struct msg_match m2 = m1;
      m2.opponent_id = clients[pairs[p].a].id;
      to_client(pairs[p].b, &m2, sizeof(m2));

      struct msg_match_bc bc = {0};
      bc.type = MSG_MATCH_BC;
      bc.pair_id = pid;
      bc.p1_id = clients[pairs[p].a].id;
      bc.p2_id = clients[pairs[p].b].id;
      snprintf(bc.p1_name, MAX_NAME, "%s", clients[pairs[p].a].name);
      snprintf(bc.p2_name, MAX_NAME, "%s", clients[pairs[p].b].name);
      to_observers(&bc, sizeof(bc));

      srv_log("scheduled #%u: %s vs %s (active=%d)", pid,
              clients[pairs[p].a].name, clients[pairs[p].b].name, n_active);
    }

    if (matches_done == n_pairs && n_active == 0) {
      srv_log("tournament finished: %d matches", n_pairs);
      send_table(1);
      struct msg_shutdown sd = {.type = MSG_SHUTDOWN};
      to_all(&sd, sizeof(sd));
      usleep(200000);
      break;
    }
  }

  srv_log("exit");
  close(udp_sock);
  return 0;
}