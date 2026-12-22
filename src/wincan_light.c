/*
 * wincan_light.c -- wincan's side of the light link (see wincan_light.h; the protocol is light.h's).
 *
 * The key is kept in lightkey.dat beside wincan.ini as a record sealed with DPAPI, which only this Windows user can open.  One connection is kept and
 * reused; wincan asks once a second, so it is never idle long enough for candled to drop it.  Only the worker thread calls wl_get.
 */
#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "wincan_light.h"
#include "light.h"
#include "light_conf.h"
#include "frames.h"

/* not "light.key": that is what the file candled printed is usually called, and import deletes it */
static const char *const STORE = "lightkey.dat", *const STORE_TMP = "lightkey.tmp";

struct stored { char magic[4]; struct light_conf_key key; };

static struct stored g_key; static int g_have_key;
static SOCKET g_s = INVALID_SOCKET;
static LightSession g_sess;
static uint32_t g_id;
static int g_answered;                  /* this connection has answered: when it breaks later, that is not a refused key */

static int random_bytes(void *p, size_t n) { return BCryptGenRandom(NULL, (PUCHAR)p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0 ? 0 : -1; }

static void key_path(const char *dir, const char *name, char *out, size_t cap) { snprintf(out, cap, "%s\\%s", dir, name); }

static int seal(const char *dir, const struct stored *s, char *msg, size_t mcap)
{
    DATA_BLOB in = { sizeof *s, (BYTE *)(uintptr_t)s }, out = { 0, NULL };
    char path[MAX_PATH + 16], tmp[MAX_PATH + 16];
    FILE *f; int ok = 0;
    key_path(dir, STORE, path, sizeof path); key_path(dir, STORE_TMP, tmp, sizeof tmp);
    if (!CryptProtectData(&in, L"wincan light key", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) { snprintf(msg, mcap, "Windows cannot seal the key (error %lu)", GetLastError()); return -1; }
    if ((f = fopen(tmp, "wb"))) {
        ok = fwrite(out.pbData, 1, out.cbData, f) == out.cbData;
        if (fclose(f) != 0) ok = 0;
        if (ok) ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        if (!ok) DeleteFileA(tmp);
    }
    LocalFree(out.pbData);
    if (!ok) snprintf(msg, mcap, "cannot write %s", path);
    return ok ? 0 : -1;
}

static int load(const char *dir)
{
    unsigned char buf[2048];
    char path[MAX_PATH + 16];
    DATA_BLOB in, out = { 0, NULL };
    FILE *f;
    size_t n;
    if (g_have_key) return 0;
    key_path(dir, STORE, path, sizeof path);
    if (!(f = fopen(path, "rb"))) return -1;
    n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    in.pbData = buf; in.cbData = (DWORD)n;
    if (!CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return -1;
    if (out.cbData == sizeof g_key && !memcmp(out.pbData, "CNDK", 4)) { memcpy(&g_key, out.pbData, sizeof g_key); g_have_key = 1; }
    light_wipe(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return g_have_key ? 0 : -1;
}

/* PowerShell 5's ">" writes UTF-16, and editors add byte order marks: make a plain copy at tmp.  1 if one was made, 0 if from is plain, -1. */
static int plain_copy(const char *from, const char *tmp)
{
    unsigned char in[8192], out[8192];
    size_t n, m = 0;
    FILE *f = fopen(from, "rb");
    if (!f) return -1;
    n = fread(in, 1, sizeof in, f);
    fclose(f);
    if (n >= 2 && in[0] == 0xff && in[1] == 0xfe) { for (size_t i = 2; i + 1 < n; i += 2) out[m++] = in[i + 1] ? '?' : in[i]; }
    else if (n >= 3 && !memcmp(in, "\xef\xbb\xbf", 3)) { memcpy(out, in + 3, n - 3); m = n - 3; }
    else return 0;
    f = fopen(tmp, "wb");
    int ok = f && fwrite(out, 1, m, f) == m;
    if (f && fclose(f) != 0) ok = 0;
    light_wipe(in, sizeof in); light_wipe(out, sizeof out);
    return ok ? 1 : -1;
}

/* 1 if from is the sealed store itself, by any spelling of its name */
static int same_file(const char *from, const char *dir)
{
    char store[MAX_PATH + 16], a[MAX_PATH + 16], b[MAX_PATH + 16];
    key_path(dir, STORE, store, sizeof store);
    if (!GetFullPathNameA(from, sizeof a, a, NULL) || !GetFullPathNameA(store, sizeof b, b, NULL)) return 0;
    return _stricmp(a, b) == 0;
}

int wl_import(const char *dir, const char *from, char *server, size_t scap, char *msg, size_t mcap)
{
    struct light_conf c;
    struct stored s;
    char tmp[MAX_PATH + 16];
    int copied, rc = -1;
    server[0] = 0;
    key_path(dir, "import.tmp", tmp, sizeof tmp);
    if ((copied = plain_copy(from, tmp)) < 0) { snprintf(msg, mcap, "cannot read %s", from); return -1; }
    light_conf_init(&c);
    if (light_conf_parse(copied ? tmp : from, &c) != 0 || c.nkeys != 1) snprintf(msg, mcap, "%s is not a key file with one key (candled --light-new-key prints one)", from);
    else {
        memcpy(s.magic, "CNDK", 4); s.key = c.keys[0];
        if (seal(dir, &s, msg, mcap) == 0) {
            snprintf(server, scap, "%s", c.server);
            if (same_file(from, dir)) snprintf(msg, mcap, "that is wincan's own sealed key; nothing to do");
            else if (DeleteFileA(from)) snprintf(msg, mcap, "the key \"%s\" is in; %s is deleted", s.key.name, from);
            else snprintf(msg, mcap, "the key \"%s\" is in; now delete %s, it holds the secret", s.key.name, from);
            g_have_key = 0;
            rc = 0;
        }
        light_wipe(&s, sizeof s);
    }
    if (copied) DeleteFileA(tmp);
    light_conf_free(&c);
    return rc;
}

int wl_new_key(const char *dir, const char *name, char *line, size_t lcap, char *msg, size_t mcap)
{
    struct stored s;
    char path[MAX_PATH + 16], id[17], sec[65];
    int rc = -1;
    key_path(dir, STORE, path, sizeof path);
    if (!light_conf_good_name(name)) { snprintf(msg, mcap, "a key's name is 1 to 64 letters, digits, dots, dashes or underscores"); return -1; }
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) { snprintf(msg, mcap, "there is a key already; delete %s first to make another", path); return -1; }
    memset(&s, 0, sizeof s); memcpy(s.magic, "CNDK", 4); snprintf(s.key.name, sizeof s.key.name, "%s", name);
    if (random_bytes(s.key.id, sizeof s.key.id) != 0 || random_bytes(s.key.secret, sizeof s.key.secret) != 0) { snprintf(msg, mcap, "no random bytes"); return -1; }
    if (seal(dir, &s, msg, mcap) == 0) {
        for (int i = 0; i < 8; i++) snprintf(id + 2 * i, 3, "%02x", s.key.id[i]);
        for (int i = 0; i < 32; i++) snprintf(sec + 2 * i, 3, "%02x", s.key.secret[i]);
        snprintf(line, lcap, "key \"%s\" %s %s candles\n", name, id, sec);
        light_wipe(sec, sizeof sec);
        rc = 0;
    }
    light_wipe(&s, sizeof s);
    return rc;
}

/* ------------------------------------------------------------------ the connection */

void wl_close(void)
{
    if (g_s != INVALID_SOCKET) closesocket(g_s);
    g_s = INVALID_SOCKET; g_answered = 0;
    light_wipe(&g_sess, sizeof g_sess);
}

static int send_all(const unsigned char *b, size_t n)
{
    while (n) { int k = send(g_s, (const char *)b, (int)n, 0); if (k <= 0) return -1; b += k; n -= (size_t)k; }
    return 0;
}

static int recv_all(unsigned char *b, size_t n)
{
    while (n) { int k = recv(g_s, (char *)b, (int)n, 0); if (k <= 0) return -1; b += k; n -= (size_t)k; }
    return 0;
}

/* connect within three seconds, then give reads and writes five */
static SOCKET dial(const char *host, int port)
{
    struct addrinfo hints, *res = NULL, *a;
    char ps[8];
    SOCKET s = INVALID_SOCKET;
    DWORD ms = 5000; BOOL one = TRUE;
    memset(&hints, 0, sizeof hints); hints.ai_socktype = SOCK_STREAM;
    snprintf(ps, sizeof ps, "%d", port);
    if (getaddrinfo(host, ps, &hints, &res) != 0) return INVALID_SOCKET;
    for (a = res; a && s == INVALID_SOCKET; a = a->ai_next) {
        SOCKET t = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        u_long nb = 1;
        if (t == INVALID_SOCKET) continue;
        ioctlsocket(t, FIONBIO, &nb);
        int ok = connect(t, a->ai_addr, (int)a->ai_addrlen) == 0;
        if (!ok && WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set w, e; struct timeval tv = { 3, 0 };
            FD_ZERO(&w); FD_SET(t, &w); FD_ZERO(&e); FD_SET(t, &e);
            ok = select(0, NULL, &w, &e, &tv) == 1 && FD_ISSET(t, &w);
        }
        nb = 0; ioctlsocket(t, FIONBIO, &nb);
        if (ok) s = t; else closesocket(t);
    }
    freeaddrinfo(res);
    if (s != INVALID_SOCKET) {
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof ms);
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&ms, sizeof ms);
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    }
    return s;
}

static int shake(const char *host, int port, char *err, size_t ecap)
{
    LightClient c;
    unsigned char hello[LIGHT_HELLO], reply[LIGHT_REPLY], r[32];
    long long off = 0;
    int rc;
    if ((g_s = dial(host, port)) == INVALID_SOCKET) { snprintf(err, ecap, "cannot reach the server"); return -1; }
    if (random_bytes(r, sizeof r) != 0) { snprintf(err, ecap, "no random bytes"); return -1; }
    light_client_hello(&c, g_key.key.id, g_key.key.secret, (uint64_t)time(NULL), r, hello);
    light_wipe(r, sizeof r);
    if (send_all(hello, sizeof hello) != 0 || recv_all(reply, sizeof reply) != 0) { snprintf(err, ecap, "no answer from the server"); return -1; }
    rc = light_client_finish(&c, reply, &g_sess, &off);
    if (rc < 0) { snprintf(err, ecap, "the server does not accept this key"); return -1; }
    if (rc > 0) { snprintf(err, ecap, "this computer's clock is %lld s off", -off); return -1; }
    return 0;
}

char *wl_get(const char *dir, const char *host, int port, const char *path, char *err, size_t ecap)
{
    unsigned char req[LIGHT_LEN + RELAY_HDR + 512 + LIGHT_TAG], len4[LIGHT_LEN], *rec = NULL;
    size_t pl;
    long n;
    char *out = NULL, *body;
    if (load(dir) != 0) { snprintf(err, ecap, "no key: wincan --light-import FILE"); return NULL; }
    if (g_s == INVALID_SOCKET && shake(host, port, err, ecap) != 0) { wl_close(); return NULL; }
    int k = snprintf((char *)req + LIGHT_LEN + RELAY_HDR, 512, "GET %s HTTP/1.1\r\nHost: light\r\n\r\n", path);
    if (k < 0 || k >= 512) return NULL;
    pl = (size_t)k;
    req[LIGHT_LEN] = RELAY_REQ; light_put_be32(req + LIGHT_LEN + 1, ++g_id); light_put_be32(req + LIGHT_LEN + 5, (uint32_t)pl);
    light_seal(&g_sess.send, req, RELAY_HDR + pl);
    if (send_all(req, LIGHT_LEN + RELAY_HDR + pl + LIGHT_TAG) != 0 || recv_all(len4, sizeof len4) != 0 || (n = light_record_len(len4)) < RELAY_HDR) goto lost;
    if (!(rec = malloc(LIGHT_LEN + (size_t)n + LIGHT_TAG + 1))) goto lost;
    memcpy(rec, len4, LIGHT_LEN);
    if (recv_all(rec + LIGHT_LEN, (size_t)n + LIGHT_TAG) != 0 || light_open(&g_sess.recv, rec, (size_t)n) != 0) goto lost;
    if (rec[LIGHT_LEN] != RELAY_RESP || light_be32(rec + LIGHT_LEN + 1) != g_id) goto lost;
    g_answered = 1; err[0] = 0;
    rec[LIGHT_LEN + n] = 0;
    char *resp = (char *)rec + LIGHT_LEN + RELAY_HDR;
    if (!strncmp(resp, "HTTP/1.1 200", 12) && (body = strstr(resp, "\r\n\r\n"))) out = _strdup(body + 4);
    free(rec);
    return out;
lost:
    snprintf(err, ecap, "%s", g_answered ? "the connection to the server was lost" : "the server refused this key");
    free(rec);
    wl_close();
    return NULL;
}
