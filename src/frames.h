/*
 * frames.h -- the frames that the relay's tunnel and the light link carry (candle-protocol(7)):
 * type (1 byte), id (4 bytes, big endian), payload length (4 bytes, big endian), payload.
 */
#ifndef FRAMES_H
#define FRAMES_H

enum { RELAY_HDR = 9, RELAY_MAX_PAYLOAD = 1 << 20 };
enum { RELAY_REQ = 1,           /* a client's request, as HTTP text (the head, to the blank line); id names it */
       RELAY_RESP = 2,          /* the answer to request id, the whole HTTP response */
       RELAY_PING = 3,          /* proves that the connection is alive */
       RELAY_PONG = 4 };        /* the answer to a ping */

#endif /* FRAMES_H */
