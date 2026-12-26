#include <cmath>
#include <cstdio>

#include "core/climb_press.h"

using rdrvr::climb::Press;
static int g_bad = 0;
static void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    g_bad += !ok;
}
static Press::In at(double now, float g, float t, bool ladder = false) {
    Press::In i;
    i.now = now, i.grip = g, i.trigger = t, i.empty = i.would = i.touch = true, i.ladder = ladder;
    return i;
}
int main() {
    {
        Press p;
        check(p.step(at(0, 1, 0, true)) == Press::kGrab, "a ladder: the grip alone takes hold");
        p.took();
        auto i = at(10, 1, 0, true);
        i.holding = i.climbing = true;
        check(p.step(i) == Press::kNone && p.wants_grip(i), "and keeps hold without the trigger");
        i.grip = 0;
        check(p.step(i) == Press::kLetGo, "the grip opened: let go");
    }
    {
        Press p;
        check(p.wants_grip(at(0, 0, 0)) == true, "a hand at a wall: its next grip is held back from its first frame");
        check(p.step(at(0, 1, 0)) == Press::kNone && p.wants_grip(at(0, 1, 0)), "a wall, the grip alone: waits, kept from the game");
        check(p.step(at(100, 1, 1)) == Press::kGrab, "the trigger 0.1 s later: takes hold");
        p.took();
        auto i = at(200, 1, 0);
        i.holding = i.climbing = true;
        check(p.step(i) == Press::kLetGo, "the trigger opened: let go");
        i.holding = i.climbing = false;
        check(p.wants_grip(i) && p.step(i) == Press::kNone, "the grip still closed then never reaches the game (no cover)");
        check(p.step(at(250, 1, 1)) == Press::kGrab, "the trigger again: takes hold again");
        p.step(at(300, 0, 0));
        check(!p.used && !p.used_trig, "all open: a fresh start");
    }
    {
        Press p;
        p.step(at(0, 1, 0));
        check(p.step(at(190, 1, 0)) == Press::kNone && p.step(at(210, 1, 0)) == Press::kPassed, "a wall, the grip alone for 0.2 s: the game's (cover)");
        auto i = at(220, 1, 0);
        check(!p.wants_grip(i) && !p.wants_trigger(i), "and it stays the game's");
        check(p.step(at(900, 1, 1)) == Press::kGrab, "the trigger much later still takes hold");
    }
    {
        Press p;
        p.step(at(0, 0, 1));
        check(p.step(at(500, 1, 1)) == Press::kGrab, "the trigger first, then the grip: takes hold");
    }
    {
        Press p;
        auto i = at(0, 1, 1);
        i.touch = false;
        check(p.step(i) == Press::kNone, "both pressed just short of the wall: waits");
        check(p.step(at(200, 1, 1)) == Press::kGrab, "touching it 0.2 s later: takes hold");
        Press q;
        q.step(i);
        i.now = 310;
        check(q.step(i) == Press::kPassed, "never touching it: over after 0.3 s");
    }
    {
        Press p;
        auto i = at(0, 1, 0);
        i.climbing = true;
        p.step(i);
        i.now = 400;
        p.step(i);
        check(p.wants_grip(i) && p.wants_trigger(i), "while the other hand climbs, nothing of a free hand reaches the game");
        i.empty = false;
        check(!p.wants_trigger(i), "but a hand with a gun in it keeps its trigger");
    }
    {
        Press p;
        auto i = at(0, 1, 0);
        i.need_trigger = false;
        check(p.step(i) == Press::kGrab && !p.wants_trigger(i), "ClimbTrigger 0: the grip alone everywhere, the trigger the game's");
    }
    {
        Press p;
        check(p.step(at(0, NAN, NAN)) == Press::kNone && !p.grip && !p.trig, "no numbers: no press");
        auto i = at(1, 1, 1);
        i.would = i.touch = false;
        check(p.step(i) == Press::kNone && !p.wants_grip(i), "in the open: the game's, as ever");
    }
    std::printf("%s\n", g_bad ? "FAILED" : "all ok");
    return g_bad;
}
