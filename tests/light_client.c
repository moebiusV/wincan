/*
 * light_client.c -- a client of the light link for the tests (tests/test_light.sh), not installed.
 *
 *   light_client [-s SECONDS] KEYFILE HOST PORT REQUEST...
 *
 * REQUEST is a path such as /pairs (the body of the answer is printed), "ping", or "wait" (a line is read from standard input first).  -s puts
 * the clock off by that many seconds.  Exit status: 0; 1 the connection was refused or lost; 3 the clocks are too far apart; 4 a bad key file.
 */
#include "light.h"
#include "light_conf.h"
#include "frames.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>

static void put_hdr(unsigned char *h, int type, uint32_t id, uint32_t len) { h[0] = (unsigned char)type; light_put_be32(h + 1, id); light_put_be32(h + 5, len); }

static int read_all(int fd, unsigned char *b, size_t n)
{
    while (n) { ssize_t k = recv(fd, b, n, 0); if (k <= 0) return -1; b += k; n -= (size_t)k; }
    return 0;
}

static unsigned char rec[LIGHT_LEN + LIGHT_MAX_RECORD + LIGHT_TAG];

/* send a frame and read the one that answers it; the length of its payload, at rec + LIGHT_LEN + RELAY_HDR, or -1 */
static long ask(int fd, LightSession *s, int type, const char *payload, size_t len)
{
    static uint32_t id;
    long n;
    put_hdr(rec + LIGHT_LEN, type, ++id, (uint32_t)len);
    if (len) memcpy(rec + LIGHT_LEN + RELAY_HDR, payload, len);
    light_seal(&s->send, rec, RELAY_HDR + len);
    if (send(fd, rec, LIGHT_LEN + RELAY_HDR + len + LIGHT_TAG, MSG_NOSIGNAL) != (ssize_t)(LIGHT_LEN + RELAY_HDR + len + LIGHT_TAG)) return -1;
    if (read_all(fd, rec, LIGHT_LEN) != 0 || (n = light_record_len(rec)) < RELAY_HDR) return -1;
    if (read_all(fd, rec + LIGHT_LEN, (size_t)n + LIGHT_TAG) != 0 || light_open(&s->recv, rec, (size_t)n) != 0) return -1;
    if (light_be32(rec + LIGHT_LEN + 1) != id) return -1;
    return n - RELAY_HDR;
}

int main(int argc, char **argv)
{
    long skew = 0, off = 0;
    long long diff = 0;
    int a = 1, fd, rc;
    struct light_conf k;
    LightClient lc; LightSession s;
    unsigned char hello[LIGHT_HELLO], reply[LIGHT_REPLY], r[32];
    struct sockaddr_in to = { .sin_family = AF_INET };
    struct timeval tv = { 10, 0 };

    if (argc > 2 && !strcmp(argv[1], "-s")) { skew = atol(argv[2]); a = 3; }
    if (argc - a < 4) { fputs("usage: light_client [-s SECONDS] KEYFILE HOST PORT REQUEST...\n", stderr); return 2; }
    light_conf_init(&k);
    if (light_conf_parse(argv[a], &k) != 0 || k.nkeys != 1) return 4;
    to.sin_port = htons((uint16_t)atoi(argv[a + 2]));
    if (inet_pton(AF_INET, argv[a + 1], &to.sin_addr) != 1) return 2;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (connect(fd, (struct sockaddr *)&to, sizeof to) != 0) { perror("light_client: connect"); return 1; }
    if (getentropy(r, 32) != 0) return 2;
    light_client_hello(&lc, k.keys[0].id, k.keys[0].secret, (uint64_t)(time(NULL) + skew), r, hello);
    if (send(fd, hello, sizeof hello, MSG_NOSIGNAL) != (ssize_t)sizeof hello || read_all(fd, reply, sizeof reply) != 0) { fputs("light_client: no answer\n", stderr); return 1; }
    rc = light_client_finish(&lc, reply, &s, &diff);
    off = (long)diff;
    if (rc < 0) { fputs("light_client: refused: not the server, or a key it does not have\n", stderr); return 1; }
    if (rc > 0) { fprintf(stderr, "light_client: the clocks differ by %ld seconds\n", off); return 3; }
    if (ask(fd, &s, RELAY_PING, NULL, 0) != 0) { fputs("light_client: refused\n", stderr); return 1; }
    for (int i = a + 3; i < argc; i++) {
        char req[2100], line[16];
        long n;
        if (!strcmp(argv[i], "wait")) { fflush(stdout); if (!fgets(line, sizeof line, stdin)) return 2; continue; }
        if (!strcmp(argv[i], "ping")) { if (ask(fd, &s, RELAY_PING, NULL, 0) != 0) return 1; puts("pong"); continue; }
        snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: light\r\n\r\n", argv[i]);
        if ((n = ask(fd, &s, RELAY_REQ, req, strlen(req))) < 0) { fputs("light_client: the connection is lost\n", stderr); return 1; }
        rec[LIGHT_LEN + RELAY_HDR + n] = 0;
        char *body = strstr((char *)rec + LIGHT_LEN + RELAY_HDR, "\r\n\r\n");
        puts(body ? body + 4 : "?");
    }
    light_conf_free(&k);
    close(fd);
    return 0;
}
