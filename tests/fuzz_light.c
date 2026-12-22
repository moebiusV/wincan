/*
 * fuzz_light.c -- libFuzzer target for what the light link takes from the network and from a key file:  make fuzz-light  (needs clang).
 * The first byte chooses: the client's hello, the server's reply, a record, or the text of a key file.
 */
#include "light.h"
#include "light_conf.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const uint8_t seed[32] = { 1 }, rnd[32] = { 2 };
    uint8_t reply[LIGHT_REPLY], hello[LIGHT_HELLO];
    LightSession s;
    if (size < 1) return 0;
    int what = data[0] % 4;
    data++; size--;
    if (what == 0 && size >= LIGHT_HELLO) {
        light_server(data, seed, 1800000000, rnd, reply, &s);
    } else if (what == 1 && size >= LIGHT_REPLY) {
        LightClient c; uint8_t id[LIGHT_ID] = { 0 }; long long off;
        light_client_hello(&c, id, seed, 1800000000, rnd, hello);
        light_client_finish(&c, data, &s, &off);
    } else if (what == 2 && size >= LIGHT_LEN + LIGHT_TAG) {
        long n = light_record_len(data);
        if (n >= 0 && (size_t)n == size - LIGHT_LEN - LIGHT_TAG) {
            uint8_t *rec = (uint8_t *)malloc(size);
            LightDir d = { { 3 }, 0 };
            memcpy(rec, data, size);
            light_open(&d, rec, (size_t)n);
            free(rec);
        }
    } else if (what == 3) {
        char path[] = "/tmp/fuzz_light.XXXXXX";
        struct light_conf k;
        int fd = mkstemp(path);
        if (fd < 0) return 0;
        if (write(fd, data, size) == (ssize_t)size) { light_conf_init(&k); light_conf_parse(path, &k); light_conf_free(&k); }
        close(fd); unlink(path);
    }
    return 0;
}
