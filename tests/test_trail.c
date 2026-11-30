#include <stdio.h>
#include <math.h>
#include "../src/trail.h"
static int fails, n;
#define CHECK(c, what) do { n++; if (!(c)) { fails++; printf("FAIL %s\n", what); } } while (0)
#define NEAR(a, b) (fabs((a) - (b)) < 1e-9)

int main(void)
{
    double p, x;
    int k;

    /* a rise to 110 and then a fall: a stop of x per cent leaves at 110 (1 - x/100) */
    {
        double o[] = { 100, 101, 105, 109, 108, 100 }, h[] = { 101, 105, 110, 110, 109, 101 };
        double l[] = { 100, 101, 104, 108, 100, 90 }, c[] = { 101, 105, 109, 109, 101, 95 };
        /* entry 100; peak 110 after bar 2; bar 4 opens 108, low 100; bar 5 opens 100, low 90 */
        CHECK(NEAR(trail_run(o, h, l, c, 0, 5, 1.0, 0), (110 * 0.99 - 100) / 100.0), "1% stop leaves at 108.9");
        CHECK(NEAR(trail_run(o, h, l, c, 0, 5, 6.0, 0), (110 * 0.94 - 100) / 100.0), "6% stop leaves at 103.4");
        k = trail_best(o, h, l, c, 0, 5, 0, &p, &x);
        CHECK(k == 10, "the tightest stop that keeps most is 1.0%");
        CHECK(NEAR(p, 0.089), "its profit is 8.9%");
        CHECK(NEAR(x, 0.10), "the excursion is 10%");
    }
    /* a gap down through the stop leaves at the open, not at the stop */
    {
        double o[] = { 100, 110, 95 }, h[] = { 101, 111, 96 }, l[] = { 100, 109, 94 }, c[] = { 101, 110, 95 };
        CHECK(NEAR(trail_run(o, h, l, c, 0, 2, 2.0, 0), -0.05), "gap exit at the open");
    }
    /* a bar's own high does not rescue its low: the stop is the one set by earlier bars */
    {
        double o[] = { 100, 100 }, h[] = { 100, 200 }, l[] = { 100, 98 }, c[] = { 100, 150 };
        CHECK(NEAR(trail_run(o, h, l, c, 0, 1, 1.0, 0), -0.01), "low is tested before the high of the same bar");
    }
    /* never stopped: valued at the last close; a steady rise keeps every stop in, the tightest wins the tie */
    {
        double o[] = { 100, 102, 104 }, h[] = { 102, 104, 106 }, l[] = { 100, 102, 104 }, c[] = { 102, 104, 106 };
        k = trail_best(o, h, l, c, 0, 2, 0, &p, &x);
        CHECK(k == 1, "tie: the tightest stop");
        CHECK(NEAR(p, 0.06) && NEAR(x, 0.06), "valued at the last close");
    }
    /* a short: entered at the first high, the stop trails the lowest low */
    {
        double o[] = { 100, 97, 95, 90.5, 90.5, 100 }, h[] = { 100, 97.5, 95.2, 90.6, 93, 101 };
        double l[] = { 98, 95, 90, 90, 90.5, 92 }, c[] = { 99, 95, 91, 90.5, 92, 100 };
        /* entry 100; the lowest low is 90 after bar 2; bar 3 opens at 90.5 and reaches 90.6; bar 4 reaches 93 */
        CHECK(NEAR(trail_run(o, h, l, c, 0, 5, 3.0, 1), (100 - 90 * 1.03) / 100.0), "short: 3% stop leaves at 92.7");
        CHECK(NEAR(trail_run(o, h, l, c, 0, 5, 1.0, 1), (100 - 90 * 1.01) / 100.0), "short: 1% stop leaves at 90.9");
        k = trail_best(o, h, l, c, 0, 5, 1, &p, &x);
        CHECK(k == 3 && NEAR(p, 0.095) && NEAR(x, 0.10), "short: best is 0.3%: bar 3 opens above that stop, so it is left at the open, 90.5");
    }
    {   /* a gap up through a short's stop leaves at the open; a bar's low does not rescue its high */
        double o[] = { 100, 90, 105 }, h[] = { 100, 91, 106 }, l[] = { 99, 89, 104 }, c[] = { 99, 90, 105 };
        CHECK(NEAR(trail_run(o, h, l, c, 0, 2, 2.0, 1), -0.05), "short: gap exit at the open");
        double o2[] = { 100, 100 }, h2[] = { 100, 102 }, l2[] = { 100, 50 }, c2[] = { 100, 60 };
        CHECK(NEAR(trail_run(o2, h2, l2, c2, 0, 1, 1.0, 1), -0.01), "short: high is tested before the low of the same bar");
    }
    /* nothing to compute */
    {
        double o[] = { 100 }, h[] = { 100 }, l[] = { 100 }, c[] = { 100 }, z[] = { 0 };
        CHECK(trail_best(o, h, l, c, 1, 0, 0, NULL, NULL) == 0, "empty range");
        CHECK(trail_best(z, z, z, z, 0, 0, 0, NULL, NULL) == 0, "entry price zero");
        k = trail_best(o, h, l, c, 0, 0, 0, &p, &x);
        CHECK(k == 1 && NEAR(p, 0) && NEAR(x, 0), "one bar: nothing gained");
    }
    /* trail_best agrees with a plain loop over the 60 levels, on a made-up series */
    {
        double o[200], h[200], l[200], c[200], s = 100; unsigned r = 12345;
        for (int i = 0; i < 200; i++) {
            r = r * 1103515245u + 12345u; double d = ((r >> 16) % 2001 - 1000) / 1000.0;
            o[i] = s; s += d; c[i] = s;
            h[i] = (o[i] > c[i] ? o[i] : c[i]) + 0.3; l[i] = (o[i] < c[i] ? o[i] : c[i]) - 0.3;
        }
        double bp = -1e9; int bk = 0;
        for (int q = 1; q <= 60; q++) { double v = trail_run(o, h, l, c, 20, 150, q / 10.0, 0); if (v > bp + 1e-12) { bp = v; bk = q; } }
        k = trail_best(o, h, l, c, 20, 150, 0, &p, &x);
        CHECK(k == bk && NEAR(p, bp), "agrees with a plain loop");
    }
    printf(fails ? "%d checks, %d FAILED\n" : "all %d checks passed\n", n, fails ? fails : 0);
    return fails != 0;
}
