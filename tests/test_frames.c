/* test_frames.c -- the frames of the relay's tunnel (candle-protocol(7), THE RELAY TUNNEL): the header is a type, an id and a length, in big endian;
 * a type or a length that is not valid is refused. */
#include <stdio.h>
#include <string.h>
#include "relay.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    unsigned char h[RELAY_HDR]; int type; uint32_t id, len;

    relay_hdr_put(h, RELAY_REQ, 0x01020304u, 0x00000bcdu);
    CHECK(h[0] == 1 && h[1] == 1 && h[2] == 2 && h[3] == 3 && h[4] == 4, "type and id, big endian");
    CHECK(h[5] == 0 && h[6] == 0 && h[7] == 0x0b && h[8] == 0xcd, "length, big endian");
    CHECK(relay_hdr_get(h, &type, &id, &len) == 0 && type == RELAY_REQ && id == 0x01020304u && len == 0xbcd, "round trip");

    for (type = RELAY_REQ; type <= RELAY_PONG; type++) {
        int t2; relay_hdr_put(h, type, 0xffffffffu, RELAY_MAX_PAYLOAD);
        CHECK(relay_hdr_get(h, &t2, &id, &len) == 0 && t2 == type && id == 0xffffffffu && len == RELAY_MAX_PAYLOAD, "type %d at the limits", type);
    }
    relay_hdr_put(h, 0, 1, 0);                   CHECK(relay_hdr_get(h, &type, &id, &len) == -1, "type 0 is refused");
    relay_hdr_put(h, RELAY_PONG + 1, 1, 0);      CHECK(relay_hdr_get(h, &type, &id, &len) == -1, "an unknown type is refused");
    relay_hdr_put(h, RELAY_RESP, 1, RELAY_MAX_PAYLOAD + 1); CHECK(relay_hdr_get(h, &type, &id, &len) == -1, "a length over the limit is refused");
    memset(h, 0xff, sizeof h);                   CHECK(relay_hdr_get(h, &type, &id, &len) == -1, "noise is refused");
    memcpy(h, "GET / HTT", 9);                   CHECK(relay_hdr_get(h, &type, &id, &len) == -1, "HTTP text is not a tunnel");

    if (fails) { printf("%d failed\n", fails); return 1; }
    printf("all frame checks passed\n");
    return 0;
}
