/*
 * relay.h -- candled's relay: a public candled that hands the candles of a home candled to clients away from home.
 *
 * The home candled dials OUT to the relay (one connection, so nothing is open at home) over TLS, with its own key, and pins the relay's
 * certificate; the relay lets it in only if its key is on the relay's tunnel list.  Clients (wincan) connect to the relay exactly as they would
 * to the home candled, with their own keys, which the relay checks against its own list of clients.  A request from a client travels down the
 * tunnel as a frame, the home candled answers it as it answers any client, and the answer comes back as a frame.  See candle-protocol(7), THE
 * RELAY TUNNEL, for the frames.
 */
#ifndef RELAY_H
#define RELAY_H

#include <stddef.h>
#include <stdint.h>
#include <openssl/ssl.h>

/* ---- the frames of the tunnel: type (1 byte), id (4 bytes, big endian), payload length (4 bytes, big endian), payload ---- */
#define RELAY_HDR          9
#define RELAY_MAX_PAYLOAD  (1 << 20)
enum { RELAY_REQ = 1,           /* relay to home: a client's request, as HTTP text (the head, to the blank line); id names it */
       RELAY_RESP = 2,          /* home to relay: the answer to request id, the whole HTTP response */
       RELAY_PING = 3,          /* home to relay, every few seconds: proves that the tunnel is alive */
       RELAY_PONG = 4 };        /* relay to home: the answer to a ping */

void relay_hdr_put(unsigned char h[RELAY_HDR], int type, uint32_t id, uint32_t len);
int  relay_hdr_get(const unsigned char h[RELAY_HDR], int *type, uint32_t *id, uint32_t *len);     /* 0, or -1 for a type or length that is not valid */

/* ---- what candled gives the relay ---- */
typedef struct {
    void (*log)(const char *fmt, ...);
    /* answer one request, given as HTTP text, the way candled answers a client; *resp is allocated (malloc) HTTP text; 0, or -1 */
    int (*answer)(const char *req, size_t n, char **resp, size_t *rn);
} RelayHooks;
void relay_init(const RelayHooks *hooks);

/* give a socket the timeouts a long connection needs: keepalive probes, and unacknowledged data given up after 30 s (a connection under a
 * network that has changed does not close by itself: candled(8), THE RELAY) */
void relay_harden_socket(int fd);

/* ---- the relay (public) side: the connection of a client key that is on the tunnel list, and of one on the clients' list; each returns when the
 * connection is over (the caller closes it) ---- */
void relay_serve_tunnel(int fd, SSL *ssl, const char *fp);
void relay_serve_client(int fd, SSL *ssl, const char *fp);

/* ---- the home side: dial HOST:PORT (or [ADDRESS]:PORT) now and whenever the tunnel is lost, in a thread of its own; tls_client_init has been
 * called; pin is the relay's certificate fingerprint.  0, or -1 for a bad address ---- */
int relay_start_client(const char *hostport, const char *pin);

#endif /* RELAY_H */
