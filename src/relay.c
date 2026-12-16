/*
 * relay.c -- candled's relay (see relay.h).
 *
 * One thread owns each end of the tunnel, and does all its reading and all its writing: an OpenSSL connection must not be read and written by
 * two threads at once.  Other threads hand it frames through a queue (link_send) and it is woken through a pipe.
 */
#ifdef HAVE_CONFIG_H
#include <config.h>
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "relay.h"
#include "tls.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <pthread.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>

static RelayHooks H;
void relay_init(const RelayHooks *hooks) { H = *hooks; }

/* ------------------------------------------------------------------ the frames */

void relay_hdr_put(unsigned char h[RELAY_HDR], int type, uint32_t id, uint32_t len)
{
    h[0] = (unsigned char)type;
    h[1] = (unsigned char)(id >> 24); h[2] = (unsigned char)(id >> 16); h[3] = (unsigned char)(id >> 8); h[4] = (unsigned char)id;
    h[5] = (unsigned char)(len >> 24); h[6] = (unsigned char)(len >> 16); h[7] = (unsigned char)(len >> 8); h[8] = (unsigned char)len;
}

int relay_hdr_get(const unsigned char h[RELAY_HDR], int *type, uint32_t *id, uint32_t *len)
{
    *type = h[0];
    *id = ((uint32_t)h[1] << 24) | ((uint32_t)h[2] << 16) | ((uint32_t)h[3] << 8) | h[4];
    *len = ((uint32_t)h[5] << 24) | ((uint32_t)h[6] << 16) | ((uint32_t)h[7] << 8) | h[8];
    if (*type < RELAY_REQ || *type > RELAY_PONG || *len > RELAY_MAX_PAYLOAD) return -1;
    return 0;
}

/* ------------------------------------------------------------------ sockets */

static int64_t mono_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec; }

void relay_harden_socket(int fd)
{
    int on = 1, idle = 20, intvl = 5, cnt = 3; unsigned int uto = 30000;
    struct timeval tv = { 15, 0 };
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof intvl);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt);
    setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &uto, sizeof uto);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);     /* a frame that stops half way */
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

static int ssl_read_full(SSL *s, unsigned char *b, size_t n)
{
    size_t got = 0;
    while (got < n) { int r = SSL_read(s, b + got, (int)(n - got)); if (r <= 0) { ERR_clear_error(); return -1; } got += (size_t)r; }
    return 0;
}

static int ssl_write_full(SSL *s, const unsigned char *b, size_t n)
{
    size_t put = 0;
    while (put < n) { int r = SSL_write(s, b + put, (int)(n - put)); if (r <= 0) { ERR_clear_error(); return -1; } put += (size_t)r; }
    return 0;
}

/* ------------------------------------------------------------------ one end of a tunnel */

typedef struct Out { struct Out *next; size_t len; unsigned char d[]; } Out;
typedef struct Link {
    SSL *ssl; int fd; int wake[2];
    pthread_mutex_t mu; pthread_cond_t idle;
    Out *qh, *qt; size_t qbytes; volatile int dead;
    int refs;                                           /* threads that may still call link_send: the owner waits for them to let go */
} Link;

static Link *link_new(int fd, SSL *ssl)
{
    Link *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    l->fd = fd; l->ssl = ssl;
    if (pipe2(l->wake, O_NONBLOCK | O_CLOEXEC) != 0) { free(l); return NULL; }
    pthread_mutex_init(&l->mu, NULL); pthread_cond_init(&l->idle, NULL);
    return l;
}

static void link_free(Link *l)
{
    for (Out *o = l->qh, *n; o; o = n) { n = o->next; free(o); }
    close(l->wake[0]); close(l->wake[1]);
    pthread_mutex_destroy(&l->mu); pthread_cond_destroy(&l->idle);
    free(l);
}

static void link_wake(Link *l) { char c = 'x'; if (write(l->wake[1], &c, 1) < 0) { /* a full pipe is awake already */ } }
static void link_kill(Link *l) { l->dead = 1; link_wake(l); }

static int link_send(Link *l, int type, uint32_t id, const void *payload, size_t len)
{
    Out *o;
    if (l->dead || len > RELAY_MAX_PAYLOAD) return -1;
    o = malloc(sizeof *o + RELAY_HDR + len);
    if (!o) return -1;
    o->next = NULL; o->len = RELAY_HDR + len;
    relay_hdr_put(o->d, type, id, (uint32_t)len);
    if (len) memcpy(o->d + RELAY_HDR, payload, len);
    pthread_mutex_lock(&l->mu);
    if (l->qbytes > (8u << 20)) { pthread_mutex_unlock(&l->mu); free(o); return -1; }      /* the other end does not read */
    if (l->qt) l->qt->next = o; else l->qh = o;
    l->qt = o; l->qbytes += o->len;
    pthread_mutex_unlock(&l->mu);
    link_wake(l);
    return 0;
}

static void link_hold(Link *l) { pthread_mutex_lock(&l->mu); l->refs++; pthread_mutex_unlock(&l->mu); }
static void link_let_go(Link *l) { pthread_mutex_lock(&l->mu); if (--l->refs == 0) pthread_cond_broadcast(&l->idle); pthread_mutex_unlock(&l->mu); }
static void link_wait_idle(Link *l) { pthread_mutex_lock(&l->mu); while (l->refs > 0) pthread_cond_wait(&l->idle, &l->mu); pthread_mutex_unlock(&l->mu); }

typedef void (*FrameFn)(Link *l, int type, uint32_t id, unsigned char *payload, uint32_t len, void *ctx);

/* Run the end of a tunnel until it breaks: write what is queued, read frames and give them to on_frame, send a ping every ping_s seconds (0: never)
 * and give up when nothing has come for silence_s (a connection can die without closing).  Returns 0 if it was killed, -1 for an error or a close,
 * -2 for silence. */
static int link_run(Link *l, int ping_s, int silence_s, FrameFn on_frame, void *ctx)
{
    int64_t last_rx = mono_s(), last_ping = last_rx;
    unsigned char *pay = malloc(RELAY_MAX_PAYLOAD);
    int rc = -1;
    if (!pay) return -1;
    for (;;) {
        struct pollfd p[2] = { { l->fd, POLLIN, 0 }, { l->wake[0], POLLIN, 0 } };
        int pend = SSL_pending(l->ssl) > 0, n;
        int64_t now;
        if (l->dead) { rc = 0; break; }
        n = poll(p, 2, pend ? 0 : 1000);
        if (n < 0 && errno != EINTR) break;
        if (p[1].revents & POLLIN) { char b[64]; while (read(l->wake[0], b, sizeof b) > 0) ; }
        for (;;) {                                                   /* write what the others have queued */
            Out *o;
            pthread_mutex_lock(&l->mu);
            o = l->qh;
            if (o) { l->qh = o->next; if (!l->qh) l->qt = NULL; l->qbytes -= o->len; }
            pthread_mutex_unlock(&l->mu);
            if (!o) break;
            if (ssl_write_full(l->ssl, o->d, o->len) < 0) { free(o); goto out; }
            free(o);
        }
        if (pend || (p[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            do {
                unsigned char h[RELAY_HDR]; int type; uint32_t id, len;
                if (ssl_read_full(l->ssl, h, RELAY_HDR) < 0) goto out;
                if (relay_hdr_get(h, &type, &id, &len) < 0) goto out;                 /* not a tunnel */
                if (len && ssl_read_full(l->ssl, pay, len) < 0) goto out;
                last_rx = mono_s();
                on_frame(l, type, id, pay, len, ctx);
            } while (SSL_pending(l->ssl) > 0);
        }
        now = mono_s();
        if (ping_s && now - last_ping >= ping_s) { link_send(l, RELAY_PING, 0, NULL, 0); last_ping = now; }
        if (now - last_rx >= silence_s) { rc = -2; break; }
    }
out:
    free(pay);
    return rc;
}

/* ------------------------------------------------------------------ the relay side */

typedef struct Waiter {
    struct Waiter *next; uint32_t id; Link *link;
    int done, ok; unsigned char *buf; size_t len;
} Waiter;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;     /* the tunnel in use and the requests waiting for an answer */
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static Link *g_link;
static Waiter *g_waiters;
static int g_nwaiters;
static uint32_t g_next_id;

static void server_frame(Link *l, int type, uint32_t id, unsigned char *payload, uint32_t len, void *ctx)
{
    (void)ctx;
    if (type == RELAY_PING) { link_send(l, RELAY_PONG, id, NULL, 0); return; }
    if (type != RELAY_RESP) return;
    pthread_mutex_lock(&g_mu);
    for (Waiter *w = g_waiters; w; w = w->next)
        if (w->id == id && w->link == l && !w->done) {
            w->buf = malloc(len ? len : 1);
            if (w->buf) { memcpy(w->buf, payload, len); w->len = len; w->ok = 1; }
            w->done = 1;
            pthread_cond_broadcast(&g_cv);
            break;
        }
    pthread_mutex_unlock(&g_mu);
}

void relay_serve_tunnel(int fd, SSL *ssl, const char *fp)
{
    Link *l = link_new(fd, ssl), *old;
    int rc;
    if (!l) return;
    relay_harden_socket(fd);
    pthread_mutex_lock(&g_mu);
    old = g_link; g_link = l;
    pthread_mutex_unlock(&g_mu);
    if (old) { H.log("relay: a new tunnel replaces the old one"); link_kill(old); }
    H.log("relay: the candle server is connected (%s)", fp);
    rc = link_run(l, 0, 45, server_frame, NULL);
    pthread_mutex_lock(&g_mu);
    if (g_link == l) g_link = NULL;
    for (Waiter *w = g_waiters; w; w = w->next) if (w->link == l && !w->done) w->done = 1;         /* done and not ok: lost */
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    link_wait_idle(l);
    H.log("relay: the candle server is gone (%s)", rc == -2 ? "silent for 45 s" : rc == 0 ? "replaced" : "connection lost");
    link_free(l);
}

static Link *acquire_link(void)
{
    Link *l;
    pthread_mutex_lock(&g_mu);
    l = g_link;
    if (l) link_hold(l);
    pthread_mutex_unlock(&g_mu);
    return l;
}

static int send_text(SSL *ssl, int code, const char *status, const char *body)
{
    char head[256]; int h = snprintf(head, sizeof head, "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: keep-alive\r\n\r\n",
                                     code, status, strlen(body));
    if (SSL_write(ssl, head, h) <= 0) return -1;
    return SSL_write(ssl, body, (int)strlen(body)) > 0 ? 0 : -1;
}

void relay_serve_client(int fd, SSL *ssl, const char *fp)
{
    char req[2049];
    (void)fd; (void)fp;
    for (;;) {
        size_t got = 0, head = 0; int complete = 0;
        Link *lk; Waiter w; struct timespec dl; int sent;
        while (got < sizeof req - 1) {
            char *e;
            int r = SSL_read(ssl, req + got, (int)(sizeof req - 1 - got));
            if (r <= 0) { ERR_clear_error(); return; }                     /* closed, or idle for too long */
            got += (size_t)r; req[got] = 0;
            if ((e = strstr(req, "\r\n\r\n"))) { head = (size_t)(e - req) + 4; complete = 1; break; }
            if ((e = strstr(req, "\n\n"))) { head = (size_t)(e - req) + 2; complete = 1; break; }
        }
        if (!complete || strncmp(req, "GET ", 4) != 0) { send_text(ssl, 400, "Bad Request", "{\"error\":\"GET only\"}"); return; }
        lk = acquire_link();
        if (!lk) { if (send_text(ssl, 503, "Service Unavailable", "{\"error\":\"the candle server is not connected to this relay\"}") < 0) return; continue; }
        memset(&w, 0, sizeof w); w.link = lk;
        pthread_mutex_lock(&g_mu);
        if (g_nwaiters >= 64) { pthread_mutex_unlock(&g_mu); link_let_go(lk); if (send_text(ssl, 503, "Service Unavailable", "{\"error\":\"too many requests\"}") < 0) return; continue; }
        w.id = ++g_next_id; w.next = g_waiters; g_waiters = &w; g_nwaiters++;
        pthread_mutex_unlock(&g_mu);
        sent = link_send(lk, RELAY_REQ, w.id, req, head) == 0;
        pthread_mutex_lock(&g_mu);
        clock_gettime(CLOCK_REALTIME, &dl); dl.tv_sec += 25;
        while (sent && !w.done) if (pthread_cond_timedwait(&g_cv, &g_mu, &dl) == ETIMEDOUT) break;
        for (Waiter **pp = &g_waiters; *pp; pp = &(*pp)->next) if (*pp == &w) { *pp = w.next; break; }
        g_nwaiters--;
        pthread_mutex_unlock(&g_mu);
        link_let_go(lk);
        if (!w.done) { free(w.buf); if (send_text(ssl, 504, "Gateway Timeout", "{\"error\":\"the candle server did not answer in time\"}") < 0) return; continue; }
        if (!w.ok) { free(w.buf); if (send_text(ssl, 502, "Bad Gateway", "{\"error\":\"the connection to the candle server was lost\"}") < 0) return; continue; }
        if (ssl_write_full(ssl, w.buf, w.len) < 0) { free(w.buf); return; }
        free(w.buf);
    }
}

/* ------------------------------------------------------------------ the home side */

typedef struct { Link *l; uint32_t id; char *req; size_t n; } Job;
static pthread_mutex_t jobs_mu = PTHREAD_MUTEX_INITIALIZER;
static int njobs;

static void *home_worker(void *arg)
{
    Job *j = arg; char *resp = NULL; size_t rn = 0;
    if (H.answer(j->req, j->n, &resp, &rn) != 0 || !resp || rn > RELAY_MAX_PAYLOAD)
        link_send(j->l, RELAY_RESP, j->id, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n", 54);
    else
        link_send(j->l, RELAY_RESP, j->id, resp, rn);
    free(resp); free(j->req);
    link_let_go(j->l);
    pthread_mutex_lock(&jobs_mu); njobs--; pthread_mutex_unlock(&jobs_mu);
    free(j);
    return NULL;
}

static void home_frame(Link *l, int type, uint32_t id, unsigned char *payload, uint32_t len, void *ctx)
{
    (void)ctx;
    if (type == RELAY_PING) { link_send(l, RELAY_PONG, id, NULL, 0); return; }
    if (type != RELAY_REQ) return;                                 /* a pong needs no answer */
    {
        static const char busy[] = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n";
        Job *j = NULL; int ok;
        pthread_mutex_lock(&jobs_mu); ok = njobs < 16; if (ok) njobs++; pthread_mutex_unlock(&jobs_mu);
        if (ok) j = calloc(1, sizeof *j);
        if (j) { j->req = malloc(len + 1); if (j->req) { memcpy(j->req, payload, len); j->req[len] = 0; } }
        if (!j || !j->req) {
            if (j) free(j);
            if (ok) { pthread_mutex_lock(&jobs_mu); njobs--; pthread_mutex_unlock(&jobs_mu); }
            link_send(l, RELAY_RESP, id, busy, sizeof busy - 1);
            return;
        }
        j->l = l; j->id = id; j->n = len;
        link_hold(l);
        {   pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&th, &at, home_worker, j) != 0) {
                link_let_go(l); free(j->req); free(j);
                pthread_mutex_lock(&jobs_mu); njobs--; pthread_mutex_unlock(&jobs_mu);
                link_send(l, RELAY_RESP, id, busy, sizeof busy - 1);
            }
            pthread_attr_destroy(&at);
        }
    }
}

static char *c_host, *c_port, *c_pin;

static int connect_timeout(int fd, const struct sockaddr *a, socklen_t alen, int ms)
{
    int fl = fcntl(fd, F_GETFL), err = 0; socklen_t el = sizeof err;
    struct pollfd p = { fd, POLLOUT, 0 };
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    if (connect(fd, a, alen) != 0 && errno != EINPROGRESS) return -1;
    if (poll(&p, 1, ms) != 1) { errno = ETIMEDOUT; return -1; }
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err) { errno = err ? err : errno; return -1; }
    fcntl(fd, F_SETFL, fl);
    return 0;
}

/* one connection to the relay, from the dial to the loss; returns the seconds it stood (0: it did not come up) and says why in *why */
static int64_t dial_once(char *why, size_t whycap)
{
    struct addrinfo hints, *res = NULL, *a;
    int fd = -1, g;
    int64_t up;
    SSL *ssl; char peerfp[TLS_FP_LEN]; const char *tw = "";
    Link *l; int rc;
    memset(&hints, 0, sizeof hints); hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    if ((g = getaddrinfo(c_host, c_port, &hints, &res)) != 0) { snprintf(why, whycap, "cannot find %s: %s", c_host, gai_strerror(g)); return 0; }
    for (a = res; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
        if (fd < 0) continue;
        if (connect_timeout(fd, a->ai_addr, a->ai_addrlen, 10000) == 0) break;
        snprintf(why, whycap, "cannot connect to %s:%s: %s", c_host, c_port, strerror(errno));
        close(fd); fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) { if (!why[0]) snprintf(why, whycap, "cannot connect to %s:%s", c_host, c_port); return 0; }
    relay_harden_socket(fd);
    ssl = tls_connect(fd, c_pin, peerfp, &tw);
    if (!ssl) {
        snprintf(why, whycap, "%s%s%s", tw, peerfp[0] ? ": it presented " : "", peerfp);
        close(fd); return 0;
    }
    l = link_new(fd, ssl);
    if (!l) { SSL_free(ssl); close(fd); snprintf(why, whycap, "out of memory"); return 0; }
    H.log("relay: connected to %s:%s (%s)", c_host, c_port, peerfp);
    up = mono_s();
    rc = link_run(l, 15, 45, home_frame, NULL);
    link_kill(l);
    link_wait_idle(l);
    up = mono_s() - up;
    snprintf(why, whycap, rc == -2 ? "the relay was silent for 45 s" : "the connection to the relay was lost");
    if (up < 3 && rc == -1)
        snprintf(why, whycap, "the relay closed the connection at once: is this candled's key on the relay's tunnel list? (candled --tunnel-authorize FINGERPRINT there)");
    SSL_shutdown(ssl); SSL_free(ssl); close(fd);
    link_free(l);
    return up > 0 ? up : 1;
}

static void *client_thread(void *arg)
{
    int backoff = 1, repeat = 0; char last[400] = "";
    (void)arg;
    for (;;) {
        char why[400] = "";
        int64_t up = dial_once(why, sizeof why);
        if (up >= 60) backoff = 1;                             /* it stood a while: this is a new trouble */
        if (strcmp(why, last) != 0) { repeat = 0; snprintf(last, sizeof last, "%s", why); H.log("relay: %s; trying again in %d s", why, backoff); }
        else if (++repeat % 20 == 0) H.log("relay: still failing (%d tries): %s", repeat, why);
        sleep((unsigned)backoff);
        backoff = backoff < 60 ? backoff * 2 : 60;
    }
    return NULL;
}

int relay_start_client(const char *hostport, const char *pin)
{
    const char *colon = strrchr(hostport, ':'), *hs = hostport; size_t hl;
    pthread_t th; pthread_attr_t at;
    char fpn[TLS_FP_LEN];
    if (!colon || colon == hostport || !colon[1] || tls_norm_fp(pin, fpn) != 0) return -1;
    hl = (size_t)(colon - hostport);
    if (hs[0] == '[' && hl > 2 && hs[hl - 1] == ']') { hs++; hl -= 2; }
    c_host = malloc(hl + 1); c_port = strdup(colon + 1); c_pin = strdup(fpn);
    if (!c_host || !c_port || !c_pin) return -1;
    memcpy(c_host, hs, hl); c_host[hl] = 0;
    pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &at, client_thread, NULL) != 0) { pthread_attr_destroy(&at); return -1; }
    pthread_attr_destroy(&at);
    return 0;
}
