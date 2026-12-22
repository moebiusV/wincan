/*
 * light_srv.c -- candled's side of the light link (see light_srv.h, light.h and candle-protocol(7)).
 *
 * One thread per connection, which reads a record, answers it and reads the next.  Every request checks that the connection's key is still in
 * the key file, so deleting a line shuts that client out at once.
 */
#ifdef HAVE_CONFIG_H
#include <config.h>
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "light_srv.h"
#include "light.h"
#include "light_conf.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>

/* ------------------------------------------------------------------ the key file */

static int random_bytes(void *p, size_t n)
{
    if (getentropy(p, n) == 0) return 0;
    fprintf(stderr, "candled: no random bytes: %s\n", strerror(errno));
    return -1;
}

static void hex(const unsigned char *b, size_t n, char *out) { for (size_t i = 0; i < n; i++) snprintf(out + 2 * i, 3, "%02x", b[i]); }

static int read_keys(const char *path, struct light_conf *c)
{
    light_conf_init(c);
    if (access(path, F_OK) != 0 && errno == ENOENT) return 0;          /* no file yet: no keys */
    return light_conf_parse(path, c);
}

/* replace path by its old text and more: written to a new file beside it and renamed into place.  A file that is there keeps its owner and mode;
 * a new one takes its directory's group and mode 0640, so that the service's user can read it. */
static int append_replace(const char *path, const char *more)
{
    char tmp[1100], dir[1024], buf[4096];
    struct stat st, ds;
    int have = stat(path, &st) == 0, in = -1, out = -1, ok = 0;
    ssize_t n;
    char *s;
    if (strlen(path) >= sizeof dir - 1) { fprintf(stderr, "candled: %s: the name is too long\n", path); return -1; }
    strcpy(dir, path);
    if ((s = strrchr(dir, '/'))) { if (s == dir) s[1] = 0; else *s = 0; } else strcpy(dir, ".");
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    if ((out = mkstemp(tmp)) < 0) goto done;
    if (have) {
        if ((in = open(path, O_RDONLY)) < 0) goto done;
        char last = '\n';
        while ((n = read(in, buf, sizeof buf)) > 0) { if (write(out, buf, (size_t)n) != n) goto done; last = buf[n - 1]; }
        if (n < 0 || (last != '\n' && write(out, "\n", 1) != 1)) goto done;
        if (fchown(out, st.st_uid, st.st_gid) != 0 && errno != EPERM) goto done;
        if (fchmod(out, st.st_mode & 0777) != 0) goto done;
    } else {
        if (stat(dir, &ds) == 0 && fchown(out, (uid_t)-1, ds.st_gid) != 0 && errno != EPERM) goto done;
        if (fchmod(out, 0640) != 0) goto done;
    }
    if (write(out, more, strlen(more)) != (ssize_t)strlen(more) || fsync(out) != 0) goto done;
    if (close(out) != 0) { out = -1; goto done; }
    out = -1;
    if (rename(tmp, path) != 0) goto done;
    ok = 1;
done:
    if (!ok) { fprintf(stderr, "candled: %s: %s\n", path, strerror(errno)); if (out >= 0 || access(tmp, F_OK) == 0) unlink(tmp); }
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    light_wipe(buf, sizeof buf);
    return ok ? 0 : -1;
}

/* add keys to the file, under a lock on its directory so that two of these commands cannot lose one another's key */
static int add_keys(const char *keyfile, const struct light_conf_key *keys, size_t nkeys)
{
    struct light_conf have;
    char dir[1024], line[400], idh[17], sech[65], date[32];
    char *s;
    time_t now = time(NULL); struct tm tm;
    int lock, rc = -1;
    snprintf(dir, sizeof dir, "%s", keyfile);
    if ((s = strrchr(dir, '/'))) { if (s == dir) s[1] = 0; else *s = 0; } else strcpy(dir, ".");
    mkdir(dir, 0755);
    if ((lock = open(dir, O_RDONLY | O_DIRECTORY)) < 0 || flock(lock, LOCK_EX) != 0) { fprintf(stderr, "candled: %s: %s\n", dir, strerror(errno)); if (lock >= 0) close(lock); return -1; }
    if (read_keys(keyfile, &have) != 0) { fprintf(stderr, "candled: %s is not a good key file; nothing was added\n", keyfile); goto done; }
    for (size_t i = 0; i < nkeys; i++)
        for (size_t j = 0; j < have.nkeys; j++) {
            if (!strcmp(have.keys[j].name, keys[i].name)) { fprintf(stderr, "candled: there is already a key named %s; delete its line in %s first\n", keys[i].name, keyfile); goto done; }
            if (!memcmp(have.keys[j].id, keys[i].id, 8)) { fprintf(stderr, "candled: that key is already in %s\n", keyfile); goto done; }
        }
    gmtime_r(&now, &tm); strftime(date, sizeof date, "%Y-%m-%d", &tm);
    for (size_t i = 0; i < nkeys; i++) {
        hex(keys[i].id, 8, idh); hex(keys[i].secret, 32, sech);
        snprintf(line, sizeof line, "key \"%s\" %s %s candles  # added %s\n", keys[i].name, idh, sech, date);
        if (append_replace(keyfile, line) != 0) goto done;
    }
    rc = 0;
done:
    light_conf_free(&have); light_wipe(line, sizeof line); light_wipe(sech, sizeof sech);
    close(lock);
    return rc;
}

int light_key_new(const char *keyfile, const char *name, const char *server)
{
    struct light_conf_key k;
    char idh[17], sech[65];
    int rc = -1;
    if (!light_conf_good_name(name)) { fputs("candled: a key's name is 1 to 64 letters, digits, dots, dashes or underscores\n", stderr); return -1; }
    memset(&k, 0, sizeof k);
    snprintf(k.name, sizeof k.name, "%s", name);
    if (random_bytes(k.id, sizeof k.id) != 0 || random_bytes(k.secret, sizeof k.secret) != 0) return -1;
    if (add_keys(keyfile, &k, 1) != 0) goto done;
    hex(k.id, 8, idh); hex(k.secret, 32, sech);
    printf("# the light link key \"%s\": keep it secret; on the computer with wincan:  wincan --light-import FILE\n", name);
    printf("key \"%s\" %s %s candles\n", name, idh, sech);
    if (server) printf("server \"light://%s\"\n", server);
    if (fflush(stdout) != 0) { fputs("candled: cannot write the key's copy\n", stderr); goto done; }
    fprintf(stderr, "candled: the key \"%s\" is in %s\n", name, keyfile);
    rc = 0;
done:
    light_wipe(&k, sizeof k); light_wipe(sech, sizeof sech);
    return rc;
}

int light_key_add(const char *keyfile, const char *from)
{
    struct light_conf in;
    int rc = -1;
    light_conf_init(&in);
    if (light_conf_parse(strcmp(from, "-") ? from : "/dev/stdin", &in) != 0) fputs("candled: that is not a key file; nothing was added\n", stderr);
    else if (in.nkeys == 0) fputs("candled: there is no key in it\n", stderr);
    else if (add_keys(keyfile, in.keys, in.nkeys) == 0) { for (size_t i = 0; i < in.nkeys; i++) printf("the key \"%s\" is in %s\n", in.keys[i].name, keyfile); rc = 0; }
    light_conf_free(&in);
    return rc;
}

/* ------------------------------------------------------------------ the keys a running candled holds */

static RelayHooks H;
static const char *kfile;
static pthread_mutex_t kmu = PTHREAD_MUTEX_INITIALIZER;
static struct light_conf kc;
static struct timespec kmtime; static off_t ksize = -1; static ino_t kino;

/* kmu held: read the file again when it has changed.  A bad line is reported by the parser and grants nothing. */
static void reload(void)
{
    struct stat st;
    if (stat(kfile, &st) != 0) { light_conf_free(&kc); ksize = -1; return; }
    if (st.st_size == ksize && st.st_ino == kino && st.st_mtim.tv_sec == kmtime.tv_sec && st.st_mtim.tv_nsec == kmtime.tv_nsec) return;
    light_conf_free(&kc);
    if (light_conf_parse(kfile, &kc) != 0) H.log("light link: %s has errors", kfile);
    ksize = st.st_size; kino = st.st_ino; kmtime = st.st_mtim;
}

/* the secret and name of a key id; 0 if it is there */
static int key_of(const unsigned char id[LIGHT_ID], unsigned char secret[32], char name[65])
{
    int rc = -1;
    pthread_mutex_lock(&kmu);
    reload();
    for (size_t i = 0; i < kc.nkeys; i++)
        if (!memcmp(kc.keys[i].id, id, LIGHT_ID)) { memcpy(secret, kc.keys[i].secret, 32); memcpy(name, kc.keys[i].name, 65); rc = 0; break; }
    pthread_mutex_unlock(&kmu);
    return rc;
}

/* ------------------------------------------------------------------ the connections */

enum { MAX_CONN = 32, MAX_UNPROVEN = 8, HANDSHAKE_MS = 5000, IDLE_MS = 45000,
       MAX_REQUEST = 2048,                                              /* the most a client's request may be, as on a relay */
       MAX_IN = RELAY_HDR + MAX_REQUEST };                              /* the longest record that is taken from a client */

static pthread_mutex_t cmu = PTHREAD_MUTEX_INITIALIZER;
static int nconn, nunproven;

static long long mono_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

/* read exactly n bytes before the deadline: a sender of one byte at a time gains nothing */
static int read_by(int fd, unsigned char *b, size_t n, long long deadline)
{
    size_t got = 0;
    while (got < n) {
        struct pollfd p = { fd, POLLIN, 0 };
        long long left = deadline - mono_ms();
        if (left <= 0) return -1;
        int r = poll(&p, 1, (int)left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        ssize_t k = recv(fd, b + got, n - got, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        got += (size_t)k;
    }
    return 0;
}

static int write_all(int fd, const unsigned char *b, size_t n)
{
    size_t put = 0;
    while (put < n) { ssize_t k = send(fd, b + put, n - put, MSG_NOSIGNAL); if (k < 0 && errno == EINTR) continue; if (k <= 0) return -1; put += (size_t)k; }
    return 0;
}

/* the next record into rec (room for LIGHT_LEN + MAX_IN + LIGHT_TAG); the length of its plaintext, or -1 */
static long read_record(int fd, LightSession *s, unsigned char *rec, long long deadline)
{
    long n;
    if (read_by(fd, rec, LIGHT_LEN, deadline) != 0) return -1;
    n = light_record_len(rec);
    if (n < 0 || n > MAX_IN) return -1;
    if (read_by(fd, rec + LIGHT_LEN, (size_t)n + LIGHT_TAG, deadline) != 0) return -1;
    return light_open(&s->recv, rec, (size_t)n) == 0 ? n : -1;
}

static int send_frame(int fd, LightSession *s, int type, uint32_t id, const void *payload, size_t len)
{
    unsigned char *rec = malloc(LIGHT_LEN + RELAY_HDR + len + LIGHT_TAG);
    int rc;
    if (!rec) return -1;
    relay_hdr_put(rec + LIGHT_LEN, type, id, (uint32_t)len);
    if (len) memcpy(rec + LIGHT_LEN + RELAY_HDR, payload, len);
    light_seal(&s->send, rec, RELAY_HDR + len);
    rc = write_all(fd, rec, LIGHT_LEN + RELAY_HDR + len + LIGHT_TAG);
    free(rec);
    return rc;
}

static void talk(int fd, int *proven)
{
    unsigned char hello[LIGHT_HELLO], reply[LIGHT_REPLY], id[LIGHT_ID], secret[32], now_secret[32], eph[32], rec[LIGHT_LEN + MAX_IN + LIGHT_TAG];
    char name[65] = "", other[65];
    LightSession s;
    long long deadline = mono_ms() + HANDSHAKE_MS;
    int known, rc;

    if (read_by(fd, hello, sizeof hello, deadline) != 0 || light_hello_id(hello, id) != 0) return;
    known = key_of(id, secret, name) == 0;
    /* a key that is not known is answered like any other, with a secret nobody holds */
    if ((!known && random_bytes(secret, 32) != 0) || random_bytes(eph, 32) != 0) return;
    rc = light_server(hello, secret, (uint64_t)time(NULL), eph, reply, &s);
    light_wipe(eph, sizeof eph);
    if (rc < 0 || write_all(fd, reply, sizeof reply) != 0) goto done;
    if (rc == 1) { if (known) H.log("light link: %s: the two clocks are more than %d seconds apart", name, LIGHT_STEP_S * LIGHT_SKEW); goto done; }

    for (;;) {
        int type; uint32_t rid, len;
        long n = read_record(fd, &s, rec, deadline);
        if (n < 0) {
            if (!*proven) H.log("light link: refused a connection: a key that is not known, or a wrong secret");
            break;
        }
        if (!*proven) {
            if (!known) break;
            *proven = 1;
            pthread_mutex_lock(&cmu); nunproven--; pthread_mutex_unlock(&cmu);
            H.log("light link: %s connected", name);
        }
        deadline = mono_ms() + IDLE_MS;
        if (n < RELAY_HDR || relay_hdr_get(rec + LIGHT_LEN, &type, &rid, &len) != 0 || len != (uint32_t)(n - RELAY_HDR)) break;
        if (key_of(id, now_secret, other) != 0 || !light_equal(secret, now_secret, 32)) { H.log("light link: %s: the key has been removed", name); break; }
        if (type == RELAY_PING) { if (send_frame(fd, &s, RELAY_PONG, rid, NULL, 0) != 0) break; }
        else if (type == RELAY_REQ) {
            char *resp = NULL; size_t rn = 0;
            if (H.answer((const char *)rec + LIGHT_LEN + RELAY_HDR, len, &resp, &rn) != 0 || !resp || rn > RELAY_MAX_PAYLOAD) { free(resp); break; }
            int w = send_frame(fd, &s, RELAY_RESP, rid, resp, rn);
            free(resp);
            if (w != 0) break;
        } else break;
    }
done:
    light_wipe(secret, sizeof secret); light_wipe(now_secret, sizeof now_secret); light_wipe(&s, sizeof s);
}

static void *conn(void *arg)
{
    int fd = (int)(intptr_t)arg, proven = 0;
    relay_harden_socket(fd);
    talk(fd, &proven);
    close(fd);
    pthread_mutex_lock(&cmu); nconn--; if (!proven) nunproven--; pthread_mutex_unlock(&cmu);
    return NULL;
}

static void *acceptor(void *arg)
{
    int ls = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(ls, NULL, NULL);
        if (fd < 0) { if (errno == EINTR) continue; H.log("light link: accept: %s", strerror(errno)); sleep(1); continue; }
        pthread_mutex_lock(&cmu);
        int busy = nconn >= MAX_CONN || nunproven >= MAX_UNPROVEN;
        if (!busy) { nconn++; nunproven++; }
        pthread_mutex_unlock(&cmu);
        if (busy) { close(fd); continue; }
        pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &at, conn, (void *)(intptr_t)fd) != 0) { pthread_mutex_lock(&cmu); nconn--; nunproven--; pthread_mutex_unlock(&cmu); close(fd); }
        pthread_attr_destroy(&at);
    }
    return NULL;
}

static int lsock = -1;

int light_listen(const char *addr, int port, const char *keyfile, const RelayHooks *hooks)
{
    int one = 1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    H = *hooks; kfile = keyfile;
    if (inet_pton(AF_INET, addr, &a.sin_addr) != 1) { fprintf(stderr, "candled: bad light-listen address %s\n", addr); return -1; }
    lsock = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lsock < 0 || setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0 || bind(lsock, (struct sockaddr *)&a, sizeof a) != 0 || listen(lsock, 16) != 0) {
        fprintf(stderr, "candled: light link: cannot listen on %s:%d: %s\n", addr, port, strerror(errno));
        return -1;
    }
    return 0;
}

int light_start(void)
{
    pthread_t th; pthread_attr_t at;
    int rc;
    pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    rc = pthread_create(&th, &at, acceptor, (void *)(intptr_t)lsock) == 0 ? 0 : -1;
    pthread_attr_destroy(&at);
    return rc;
}
