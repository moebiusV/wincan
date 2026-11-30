/* trail.h -- which trailing stop would have paid most.
 *
 * A long is entered at the low of the first bar of a stretch of bars.  For each stop
 * from 0.1 to 6.0 per cent below the highest high so far (in steps of 0.1) the
 * stretch is replayed and the stop that ended with the largest profit is reported.
 * A short is the mirror: entered at the high of the first bar, the stop trails the
 * lowest low so far by that many per cent above it, and a profit is a fall.
 *
 * A bar holds only its open, high, low and close, so the order inside a bar is not
 * known; the rule is the cautious one: the stop in force is the one set by the bars
 * before, a bar's low is tested against it before its high can raise it, and a bar
 * that opens at or below the stop (above it, for a short) is left at its open.  The first bar cannot stop
 * the trade out.  One trade, no re-entry; a trade never stopped out is valued at the
 * last close.  Of equal results the tightest stop wins.
 */
#ifndef TRAIL_H
#define TRAIL_H

#define TRAIL_STEPS 60                       /* 0.1, 0.2 ... 6.0 per cent */

/* the return on the entry price of one stop, pct per cent, over the bars from..to */
static inline double trail_run(const double *o, const double *h, const double *l, const double *c,
                               int from, int to, double pct, int is_short)
{
    if (is_short) {
        double entry = h[from], low = l[from], f = 1.0 + pct / 100.0;
        for (int i = from + 1; i <= to; i++) {
            double stop = low * f;
            if (o[i] >= stop) return (entry - o[i]) / entry;
            if (h[i] >= stop) return (entry - stop) / entry;
            if (l[i] < low) low = l[i];
        }
        return (entry - c[to]) / entry;
    }
    double entry = l[from], peak = h[from], f = 1.0 - pct / 100.0;
    for (int i = from + 1; i <= to; i++) {
        double stop = peak * f;
        if (o[i] <= stop) return (o[i] - entry) / entry;
        if (l[i] <= stop) return (stop - entry) / entry;
        if (h[i] > peak) peak = h[i];
    }
    return (c[to] - entry) / entry;
}

/* the best stop in tenths of a per cent (1..60), or 0 when there is nothing to
 * compute (no bars, or an entry price that is not positive).  *profit: its return on
 * the entry price; *excursion: the entry to the highest high of the bars, on the
 * entry price (so profit / excursion is the share of the move that the stop kept;
 * for a short the entry to the lowest low).  Either pointer may be NULL. */
static inline int trail_best(const double *o, const double *h, const double *l, const double *c,
                             int from, int to, int is_short, double *profit, double *excursion)
{
    int best = 0; double bp = 0, top, entry;
    if (from < 0 || to < from || !(l[from] > 0)) return 0;
    entry = is_short ? h[from] : l[from];
    top = is_short ? l[from] : h[from];
    for (int i = from + 1; i <= to; i++) { if (is_short ? l[i] < top : h[i] > top) top = is_short ? l[i] : h[i]; }
    for (int k = 1; k <= TRAIL_STEPS; k++) {
        double p = trail_run(o, h, l, c, from, to, k / 10.0, is_short);
        if (best == 0 || p > bp + 1e-12) { best = k; bp = p; }
    }
    if (profit) *profit = bp;
    if (excursion) *excursion = (is_short ? entry - top : top - entry) / entry;
    return best;
}

#endif
