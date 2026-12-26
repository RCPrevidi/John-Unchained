#include <cmath>
#include <cstdio>

#include "core/ladder_vault.h"

using rdrvr::ladder::Vault;
static int g_bad = 0;
static void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_bad;
}

int main() {
    const float top = 66.25f;
    {
        Vault v;
        check(!v.held(63.6f, 65.05f, false), "climbing: a lower rung never vaults");
        check(!v.held(64.6f, 65.05f, false), "climbing: the waist over a lower rung never vaults");
        check(!v.held(65.0f, top, true), "the last rung, the waist under the hand: not yet");
        check(!v.held(65.24f, top, true), "1 cm under the hand: not yet");
        check(v.held(65.26f, top, true), "the waist over the hand at the last rung: over the edge");
    }
    {
        Vault v;
        check(!v.held(66.45f, top, true), "gripped from the roof: stays");
        check(!v.held(65.8f, top, true) && !v.held(65.3f, top, true), "going down past it: stays");
        check(!v.held(65.2f, top, true) && !v.held(65.26f, top, true), "a 5 cm wobble at the waist: stays");
        check(!v.held(64.9f, top, true) && v.held(65.3f, top, true), "down below it and pulled up again: over the edge");
    }
    {
        Vault v;
        v.held(65.0f, top, true);
        v.reset();
        check(!v.held(65.3f, top, true), "let go in between: the climb starts anew");
    }
    {
        Vault v;
        v.held(65.0f, top, true);
        check(!v.held(NAN, top, true) && !v.held(65.3f, NAN, true), "a height that is no number: never");
        Vault w;
        w.held(NAN, top, true);
        check(!w.from_below, "nor does it count as coming from below");
    }
    check(Vault::its_top(66.45f, 66.25f) && Vault::its_top(69.62f, 69.45f) && Vault::its_top(79.37f, 78.97f), "the ledges in the log are the ladders' tops");
    check(!Vault::its_top(65.0f, top) && !Vault::its_top(67.2f, top) && !Vault::its_top(NAN, top), "a counter below, a ledge far over, no number: not its top");
    std::printf("%s\n", g_bad ? "FAILED" : "all ok");
    return g_bad;
}
