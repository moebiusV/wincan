/*
 * wincan_light.h -- wincan's side of the light link (wincan(1), candle-protocol(7)): the key, kept sealed by Windows for this user, and the
 * connection.  dir is the directory of wincan.ini; msg and err get words for the user.
 */
#ifndef WINCAN_LIGHT_H
#define WINCAN_LIGHT_H

#include <stddef.h>

/* Take the key of the file candled printed, seal it in dir and delete the file.  server gets the file's "light://HOST:PORT", or "".  0 or -1. */
int wl_import(const char *dir, const char *from, char *server, size_t scap, char *msg, size_t mcap);

/* Make a key named name and seal it in dir; line gets the line to give candled (--light-add-key).  0 or -1. */
int wl_new_key(const char *dir, const char *name, char *line, size_t lcap, char *msg, size_t mcap);

/* GET path over the link, connecting first if need be: the body (malloc) of a 200, else NULL.  err is "" after any answer. */
char *wl_get(const char *dir, const char *host, int port, const char *path, char *err, size_t ecap);
void wl_close(void);

#endif /* WINCAN_LIGHT_H */
