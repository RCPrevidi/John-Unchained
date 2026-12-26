#include "core/satchel_zone.h"

#include <cmath>
#include <cstdio>

using rdrvr::satchel::zone_reached;
static int g_fail = 0;
static void check(bool ok, const char* what) {
    if (!ok) ++g_fail, std::printf("FAIL %s\n", what);
}
int main() {
    const float none = 1e9f, keep = 0.02f, stick = 0.03f;
    check(zone_reached(0.05f, 0.10f, false, none, keep, stick), "inside, no other holster");
    check(zone_reached(0.0f, 0.10f, false, none, keep, stick), "at its middle");
    check(!zone_reached(0.11f, 0.10f, false, none, keep, stick), "outside");
    check(zone_reached(0.11f, 0.10f, true, none, keep, stick), "just outside, was in: kept");
    check(!zone_reached(0.13f, 0.10f, true, none, keep, stick), "well outside, was in: let go");
    check(!zone_reached(0.05f, 0.10f, false, 0.04f, keep, stick), "another holster nearer");
    check(zone_reached(0.05f, 0.10f, false, 0.06f, keep, stick), "nearer than the other");
    check(zone_reached(0.05f, 0.10f, true, 0.04f, keep, stick), "was in: the other a little nearer does not take it");
    check(!zone_reached(0.08f, 0.10f, true, 0.04f, keep, stick), "was in: the other much nearer does");
    check(!zone_reached(0.0f, 0.0f, true, none, keep, stick), "no size");
    check(!zone_reached(NAN, 0.10f, true, none, keep, stick), "NaN distance");
    check(!zone_reached(0.05f, NAN, false, none, keep, stick), "NaN size");
    std::printf(g_fail ? "%d failed\n" : "satchel_zone: all passed\n", g_fail);
    return g_fail != 0;
}
