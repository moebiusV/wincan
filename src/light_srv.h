/*
 * light_srv.h -- candled's side of the light link (candled(8), THE LIGHT LINK): the key commands and the listener.  The protocol is light.h's.
 */
#ifndef LIGHT_SRV_H
#define LIGHT_SRV_H

#include "relay.h"                      /* RelayHooks and the frames, which the records carry */

/* Make a key named name, add it to keyfile, and print the client's copy of it on standard output, with a server line when server (HOST:PORT)
 * is not NULL.  0, or -1 with a message on standard error. */
int light_key_new(const char *keyfile, const char *name, const char *server);

/* Add to keyfile the keys of the client's file from (a path; "-" is standard input).  0, or -1 with a message. */
int light_key_add(const char *keyfile, const char *from);

/* Listen on addr:port for connections that prove a key of keyfile; 0, or -1 with a message.  light_start then serves them, in threads of its
 * own: two calls, because candled becomes a daemon between them. */
int light_listen(const char *addr, int port, const char *keyfile, const RelayHooks *hooks);
int light_start(void);

#endif /* LIGHT_SRV_H */
