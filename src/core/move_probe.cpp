#include "core/move_probe.h"

#include <windows.h>
#include <tlhelp32.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "common/rdrvr_api.h"
#include "core/anchors.h"
#include "core/api.h"
#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"

namespace rdrvr::move_probe {
namespace {

bool raw(uintptr_t a, void* out, size_t n) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(a), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class T>
bool rd(uintptr_t a, T* out) {
    return a && raw(a, out, sizeof(T));
}
template <class T>
bool wr(uintptr_t a, T v) {
    __try {
        *reinterpret_cast<T*>(a) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uintptr_t actor_of_handle(uint32_t h) {
    uintptr_t pool = 0, obj = 0, apool = 0, actor = 0;
    uint16_t gen = 0, idx = 0, agen = 0, sgen = 0;
    if (!rd(anchors::addr(anchors::Id::ObjectsPool), &pool) || !pool) return 0;
    const uintptr_t slot = pool + static_cast<uintptr_t>(h & 0xffff) * 0x10;
    if (!rd(slot + 8, &gen) || gen != static_cast<uint16_t>(h >> 16) || !rd(slot, &obj) || !obj) return 0;
    if (!rd(obj + 0xb0, &idx) || !rd(obj + 0xb2, &agen) || !rd(anchors::addr(anchors::Id::ActorPool), &apool) || !apool) return 0;
    if (!rd(apool + idx * 0x10u + 8, &sgen) || sgen != agen || !rd(apool + idx * 0x10u, &actor)) return 0;
    return actor;
}
uintptr_t player_actor() {
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.object) return 0;
    return actor_of_handle(static_cast<uint32_t>(st.object));
}

uintptr_t base_of(const std::string& s) {
    if (s.rfind("0x", 0) == 0) return static_cast<uintptr_t>(std::strtoull(s.c_str(), nullptr, 16));
    const uintptr_t actor = player_actor();
    if (!actor) return 0;
    if (s == "actor") return actor;
    uintptr_t ped = 0, mover = 0, K = 0, loco = 0;
    if (s == "mover") return rd(actor + 0x88, &mover) ? mover : 0;
    if (!rd(actor + 0x38, &ped) || !ped) return 0;
    if (s == "ped") return ped;
    if (!rd(ped + 0xaa8, &K) || !K) return 0;
    if (s == "K") return K;
    if (s == "loco") return rd(K + 0x58, &loco) ? loco : 0;
    return 0;
}

std::string rva_text(uintptr_t a) {
    char b[48];
    const uintptr_t lo = anchors::base();
    if (a >= lo && a < lo + 0x4000000) std::snprintf(b, sizeof(b), "+%llx", static_cast<unsigned long long>(a - lo));
    else std::snprintf(b, sizeof(b), "%llx", static_cast<unsigned long long>(a));
    return b;
}

struct Hit {
    std::atomic<uint64_t> key[4];
    std::atomic<uint64_t> n;
    std::atomic<uint64_t> tid;
    uint64_t reg[10];
};
const char* const kRegNames[10] = {"rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "r12", "r13", "r14", "r15"};
constexpr int kHits = 96;
Hit g_hits[kHits];
std::atomic<int> g_nhits{0};
std::atomic_flag g_hits_lock = ATOMIC_FLAG_INIT;
std::atomic<uint64_t> g_total{0}, g_overflow{0};
std::atomic<bool> g_armed{false};
std::atomic<uintptr_t> g_watch{0};
PVOID g_veh = nullptr;

void callers(CONTEXT c, uint64_t out[4]) {
    out[0] = c.Rip;
    for (int i = 1; i < 4; ++i) {
        out[i] = 0;
        __try {
            DWORD64 image = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
            if (fn) {
                PVOID hd = nullptr;
                DWORD64 est = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &hd, &est, nullptr);
            } else {
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
            }
            if (!c.Rip) return;
            out[i] = c.Rip;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return;
        }
    }
}

void record(const CONTEXT* c) {
    uint64_t k[4];
    callers(*c, k);
    g_total.fetch_add(1, std::memory_order_relaxed);
    const int n = g_nhits.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        Hit& h = g_hits[i];
        if (h.key[0].load(std::memory_order_relaxed) == k[0] && h.key[1].load(std::memory_order_relaxed) == k[1] &&
            h.key[2].load(std::memory_order_relaxed) == k[2] && h.key[3].load(std::memory_order_relaxed) == k[3]) {
            h.n.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    while (g_hits_lock.test_and_set(std::memory_order_acquire)) {
    }
    const int m = g_nhits.load(std::memory_order_relaxed);
    if (m >= kHits) {
        g_overflow.fetch_add(1, std::memory_order_relaxed);
    } else {
        Hit& h = g_hits[m];
        for (int j = 0; j < 4; ++j) h.key[j].store(k[j], std::memory_order_relaxed);
        h.n.store(1, std::memory_order_relaxed);
        h.tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
        const uint64_t r[10] = {c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->Rbp, c->R12, c->R13, c->R14, c->R15};
        std::memcpy(h.reg, r, sizeof(r));
        g_nhits.store(m + 1, std::memory_order_release);
    }
    g_hits_lock.clear(std::memory_order_release);
}

LONG CALLBACK veh(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    if (!(c->Dr6 & 1)) return EXCEPTION_CONTINUE_SEARCH;
    if (g_armed.load(std::memory_order_relaxed)) record(c);
    c->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

int set_dr0(uintptr_t addr, bool rw, int len) {
    const DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    int changed = 0;
    THREADENTRY32 te{sizeof(te)};
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
        HANDLE th = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (!th) continue;
        if (SuspendThread(th) != static_cast<DWORD>(-1)) {
            CONTEXT c{};
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(th, &c)) {
                c.Dr7 &= ~(0x3ull | (0xfull << 16));
                if (addr) {
                    c.Dr0 = addr;
                    const uint64_t rwb = rw ? 3 : 1, lenb = len == 8 ? 2 : len == 2 ? 1 : len == 1 ? 0 : 3;
                    c.Dr7 |= 1ull | (rwb << 16) | (lenb << 18);
                } else {
                    c.Dr0 = 0;
                }
                c.Dr6 = 0;
                if (SetThreadContext(th, &c)) ++changed;
            }
            ResumeThread(th);
        }
        CloseHandle(th);
    }
    CloseHandle(snap);
    return changed;
}

std::string hwbp(const std::vector<std::string>& t) {
    if (t.size() >= 3 && t[2] == "off") {
        g_armed = false;
        const int n = set_dr0(0, false, 4);
        log::info("[move] hwbp off: %d threads cleared, %llu writes seen", n, static_cast<unsigned long long>(g_total.load()));
        return "off, threads " + std::to_string(n) + ", writes " + std::to_string(g_total.load());
    }
    if (t.size() < 4) return "ERROR usage: move hwbp <base> <off> [w|rw] [4|8] | move hwbp off";
    const uintptr_t b = base_of(t[2]);
    if (!b) return "ERROR base " + t[2] + " not found";
    const uintptr_t a = b + static_cast<uintptr_t>(std::strtoull(t[3].c_str(), nullptr, 16));
    const bool rw = t.size() >= 5 && t[4] == "rw";
    const int len = t.size() >= 6 ? std::atoi(t[5].c_str()) : 4;
    if (a % static_cast<uintptr_t>(len)) return "ERROR the address is not aligned to the length";
    if (!g_veh) g_veh = AddVectoredExceptionHandler(1, veh);
    if (!g_veh) return "ERROR no vectored handler";
    for (int i = 0; i < kHits; ++i) g_hits[i].n.store(0);
    g_nhits = 0;
    g_total = 0;
    g_overflow = 0;
    g_watch = a;
    g_armed = true;
    const int n = set_dr0(a, rw, len);
    char buf[160];
    std::snprintf(buf, sizeof(buf), "armed %s at %llx (%s+%s), len %d, threads %d", rw ? "rw" : "w",
                  static_cast<unsigned long long>(a), t[2].c_str(), t[3].c_str(), len, n);
    log::info("[move] hwbp %s", buf);
    return buf;
}

std::string hits() {
    std::string out = "total " + std::to_string(g_total.load()) + " overflow " + std::to_string(g_overflow.load());
    const int n = g_nhits.load();
    for (int i = 0; i < n; ++i) {
        const Hit& h = g_hits[i];
        out += "\n  n " + std::to_string(h.n.load()) + " tid " + std::to_string(h.tid.load()) + ":";
        for (int j = 0; j < 4; ++j) out += " " + rva_text(h.key[j].load());
        out += "\n     ";
        for (int j = 0; j < 10; ++j) {
            char b[40];
            std::snprintf(b, sizeof(b), " %s %llx", kRegNames[j], static_cast<unsigned long long>(h.reg[j]));
            out += b;
        }
    }
    log::info("[move] hits: %s", out.c_str());
    return out;
}

std::string dump(const std::vector<std::string>& t) {
    if (t.size() < 4) return "ERROR usage: move dump <base> <off> [n]";
    const uintptr_t b = base_of(t[2]);
    if (!b) return "ERROR base " + t[2] + " not found";
    const uintptr_t a = b + static_cast<uintptr_t>(std::strtoull(t[3].c_str(), nullptr, 16));
    int n = t.size() >= 5 ? std::atoi(t[4].c_str()) : 16;
    if (n < 1 || n > 64) n = 16;
    std::string out;
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%llx:", static_cast<unsigned long long>(a));
    out += buf;
    for (int i = 0; i < n; ++i) {
        uint32_t v = 0;
        if (!rd(a + i * 4, &v)) return out + " ERROR unreadable";
        float f;
        std::memcpy(&f, &v, 4);
        std::snprintf(buf, sizeof(buf), "%s+%x %.4g (%08x)", i % 4 ? " " : "\n ", static_cast<unsigned>(std::strtoull(t[3].c_str(), nullptr, 16) + i * 4), f, v);
        out += buf;
    }
    return out;
}

std::string actor_text() {
    RdrvrActorState st{};
    if (!api::actor_state(&st)) return "ERROR no actor state";
    const uintptr_t actor = player_actor();
    uintptr_t ped = 0, mover = 0, K = 0, loco = 0;
    float mp[3] = {};
    int32_t move = -1;
    float speed = 0;
    if (actor) {
        rd(actor + 0x38, &ped);
        rd(actor + 0x88, &mover);
    }
    if (mover) raw(mover + 0x70, mp, sizeof(mp));
    if (ped && rd(ped + 0xaa8, &K) && K && rd(K + 0x58, &loco) && loco) {
        rd(loco + 0x16f4, &move);
        rd(loco + 0x17b8, &speed);
    }
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "actor %llx ped %llx mover %llx K %llx loco %llx | GET_POSITION %.3f %.3f %.3f heading %.1f | mover+0x70 %.3f "
                  "%.3f %.3f | loco move %d speed %.3f | flags %u mount %d",
                  static_cast<unsigned long long>(actor), static_cast<unsigned long long>(ped), static_cast<unsigned long long>(mover),
                  static_cast<unsigned long long>(K), static_cast<unsigned long long>(loco), st.pos[0], st.pos[1], st.pos[2],
                  st.heading_deg, mp[0], mp[1], mp[2], move, speed, st.flags, st.mount);
    return buf;
}

struct RecJob {
    double seconds;
    uintptr_t collider;
    wchar_t path[MAX_PATH];
};
std::atomic<bool> g_recording{false};
DWORD WINAPI rec_thread(void* p) {
    RecJob* job = static_cast<RecJob*>(p);
    FILE* f = nullptr;
    if (_wfopen_s(&f, job->path, L"w") != 0 || !f) {
        g_recording = false;
        delete job;
        return 0;
    }
    std::fprintf(f, "t_ms,x,y,z,move,speed,vx,vy,vz\n");
    const double t0 = log::now_ms();
    float last[3] = {1e9f, 1e9f, 1e9f};
    int rows = 0;
    while (log::now_ms() - t0 < job->seconds * 1000.0) {
        const uintptr_t mover = base_of("mover"), loco = base_of("loco");
        float p3[3] = {};
        int32_t move = -1;
        float speed = 0;
        if (mover && raw(mover + 0x70, p3, sizeof(p3)) && (p3[0] != last[0] || p3[1] != last[1] || p3[2] != last[2])) {
            if (loco) {
                rd(loco + 0x16f4, &move);
                rd(loco + 0x17b8, &speed);
            }
            float v3[3] = {};
            if (job->collider) raw(job->collider + 0x120, v3, sizeof(v3));
            std::fprintf(f, "%.2f,%.4f,%.4f,%.4f,%d,%.4f,%.4f,%.4f,%.4f\n", log::now_ms() - t0, p3[0], p3[1], p3[2], move, speed, v3[0],
                         v3[1], v3[2]);
            std::memcpy(last, p3, sizeof(last));
            ++rows;
        }
        Sleep(1);
    }
    std::fclose(f);
    log::info("[move] rec done: %d rows", rows);
    g_recording = false;
    delete job;
    return 0;
}

std::string rec(const std::vector<std::string>& t) {
    if (t.size() < 4) return "ERROR usage: move rec <seconds> <file> [0x<collider>]";
    bool expected = false;
    if (!g_recording.compare_exchange_strong(expected, true)) return "ERROR already recording";
    RecJob* job = new RecJob{};
    job->seconds = std::atof(t[2].c_str());
    if (job->seconds <= 0 || job->seconds > 120) job->seconds = 10;
    job->collider = t.size() >= 5 ? static_cast<uintptr_t>(std::strtoull(t[4].c_str(), nullptr, 16)) : 0;
    wchar_t name[MAX_PATH] = {};
    MultiByteToWideChar(CP_UTF8, 0, t[3].c_str(), -1, name, MAX_PATH);
    log::path_in_game_dir(name, job->path, MAX_PATH);
    if (HANDLE th = CreateThread(nullptr, 0, rec_thread, job, 0, nullptr)) {
        CloseHandle(th);
        return "recording " + t[3];
    }
    g_recording = false;
    delete job;
    return "ERROR no thread";
}

constexpr uintptr_t kUpdatePosRva = 0x8dcb70;
const uint8_t kUpdatePosHead[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x30};
using UpdPos_t = void(__fastcall*)(uintptr_t, const float*, const float*);
UpdPos_t o_updpos = nullptr;
std::atomic<bool> g_hooked{false};
std::atomic<uintptr_t> g_col{0}, g_find{0};
std::atomic<bool> g_driving{false};
std::atomic<float> g_dvx{0.0f}, g_dvz{0.0f}, g_last_dt{0.0f}, g_in_v[3];
std::atomic<double> g_drive_until{0.0};
std::atomic<uint64_t> g_steps{0}, g_driven{0};

void __fastcall hk_updpos(uintptr_t col, const float* dt, const float* r8) {
    const uintptr_t find = g_find.load(std::memory_order_relaxed);
    if (find) {
        uintptr_t m = 0;
        if (rd(col + 0x18, &m) && m == find) {
            g_col.store(col, std::memory_order_relaxed);
            g_find.store(0, std::memory_order_relaxed);
        }
    }
    if (col && col == g_col.load(std::memory_order_relaxed)) {
        g_steps.fetch_add(1, std::memory_order_relaxed);
        float v[4] = {};
        if (raw(col + 0x120, v, sizeof(v))) {
            for (int i = 0; i < 3; ++i) g_in_v[i].store(v[i], std::memory_order_relaxed);
            float d = 0;
            if (rd(reinterpret_cast<uintptr_t>(dt), &d)) g_last_dt.store(d, std::memory_order_relaxed);
            if (g_driving.load(std::memory_order_relaxed) && log::now_ms() < g_drive_until.load(std::memory_order_relaxed)) {
                float mass = 0;
                rd(col + 0xbc, &mass);
                const float vx = g_dvx.load(std::memory_order_relaxed), vz = g_dvz.load(std::memory_order_relaxed);
                wr<float>(col + 0x120, vx);
                wr<float>(col + 0x128, vz);
                wr<float>(col + 0x140, vx * mass);
                wr<float>(col + 0x148, vz * mass);
                g_driven.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    o_updpos(col, dt, r8);
}

constexpr uintptr_t kMoverVelRva = 0x554600;
const uint8_t kMoverVelHead[] = {0x48, 0x8b, 0xc4, 0x56, 0x57, 0x48, 0x81, 0xec, 0x18, 0x02, 0x00, 0x00};
using MoverVel_t = uint64_t(__fastcall*)(uintptr_t, uint64_t, float*, float*, uint64_t);
MoverVel_t o_movervel = nullptr;
std::atomic<bool> g_hooked2{false};
std::atomic<uintptr_t> g_inner{0};
std::atomic<int> g_drive2{0};
std::atomic<uint64_t> g_mv_calls{0}, g_mv_driven{0};
std::atomic<float> g_mv_in[3], g_mv_r9[3];

uint64_t __fastcall hk_movervel(uintptr_t self, uint64_t dl, float* vel, float* r9, uint64_t a5) {
    if (self && self == g_inner.load(std::memory_order_relaxed) && vel) {
        g_mv_calls.fetch_add(1, std::memory_order_relaxed);
        float v[4] = {}, w[4] = {};
        if (raw(reinterpret_cast<uintptr_t>(vel), v, sizeof(v))) {
            for (int i = 0; i < 3; ++i) g_mv_in[i].store(v[i], std::memory_order_relaxed);
            if (r9 && raw(reinterpret_cast<uintptr_t>(r9), w, sizeof(w)))
                for (int i = 0; i < 3; ++i) g_mv_r9[i].store(w[i], std::memory_order_relaxed);
            if (g_drive2.load(std::memory_order_relaxed) && log::now_ms() < g_drive_until.load(std::memory_order_relaxed)) {
                wr<float>(reinterpret_cast<uintptr_t>(vel), g_dvx.load(std::memory_order_relaxed));
                wr<float>(reinterpret_cast<uintptr_t>(vel) + 8, g_dvz.load(std::memory_order_relaxed));
                g_mv_driven.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    return o_movervel(self, dl, vel, r9, a5);
}

constexpr uintptr_t kMoverUpdRva = 0x554f60;
const uint8_t kMoverUpdHead[] = {0x48, 0x8b, 0xc4, 0x4c, 0x89, 0x48, 0x20, 0x4c, 0x89, 0x40, 0x18, 0x48, 0x89, 0x50, 0x10};
using MoverUpd_t = uint64_t(__fastcall*)(uintptr_t, const float*, const float*, const float*, uint64_t, uint64_t, uint64_t, uint64_t);
MoverUpd_t o_moverupd = nullptr;
std::atomic<bool> g_hooked3{false};
std::atomic<int> g_drive3{0};
std::atomic<uint64_t> g_mu_calls{0}, g_mu_driven{0};
std::atomic<float> g_mu_in[3], g_mu_r9[3], g_mu_dt{0.0f};

uint64_t __fastcall hk_moverupd(uintptr_t self, const float* dt, const float* vel, const float* r9, uint64_t a5, uint64_t a6, uint64_t a7,
                                 uint64_t a8) {
    if (self && self == g_inner.load(std::memory_order_relaxed) && vel) {
        g_mu_calls.fetch_add(1, std::memory_order_relaxed);
        alignas(16) float v[4] = {};
        float w[4] = {}, d = 0;
        if (raw(reinterpret_cast<uintptr_t>(vel), v, sizeof(v))) {
            for (int i = 0; i < 3; ++i) g_mu_in[i].store(v[i], std::memory_order_relaxed);
            if (r9 && raw(reinterpret_cast<uintptr_t>(r9), w, sizeof(w)))
                for (int i = 0; i < 3; ++i) g_mu_r9[i].store(w[i], std::memory_order_relaxed);
            if (dt && rd(reinterpret_cast<uintptr_t>(dt), &d)) g_mu_dt.store(d, std::memory_order_relaxed);
            if (g_drive3.load(std::memory_order_relaxed) && log::now_ms() < g_drive_until.load(std::memory_order_relaxed)) {
                v[0] = g_dvx.load(std::memory_order_relaxed);
                v[2] = g_dvz.load(std::memory_order_relaxed);
                g_mu_driven.fetch_add(1, std::memory_order_relaxed);
                return o_moverupd(self, dt, v, r9, a5, a6, a7, a8);
            }
        }
    }
    return o_moverupd(self, dt, vel, r9, a5, a6, a7, a8);
}

std::string drive_text() {
    char b[640];
    std::snprintf(b, sizeof(b),
                  "hook %d collider %llx steps %llu driven %llu dt %.5f in v %.3f %.3f %.3f | driving %d (mode %s) %.2f %.2f | mover vel hook %d "
                  "inner %llx calls %llu driven %llu in %.3f %.3f %.3f r9 %.3f %.3f %.3f",
                  g_hooked.load() ? 1 : 0, static_cast<unsigned long long>(g_col.load()), static_cast<unsigned long long>(g_steps.load()),
                  static_cast<unsigned long long>(g_driven.load()), g_last_dt.load(), g_in_v[0].load(), g_in_v[1].load(), g_in_v[2].load(),
                  (g_driving.load() || g_drive2.load()) && log::now_ms() < g_drive_until.load() ? 1 : 0, g_drive2.load() ? "mover" : "collider",
                  g_dvx.load(), g_dvz.load(), g_hooked2.load() ? 1 : 0, static_cast<unsigned long long>(g_inner.load()),
                  static_cast<unsigned long long>(g_mv_calls.load()), static_cast<unsigned long long>(g_mv_driven.load()), g_mv_in[0].load(),
                  g_mv_in[1].load(), g_mv_in[2].load(), g_mv_r9[0].load(), g_mv_r9[1].load(), g_mv_r9[2].load());
    char c[320];
    std::snprintf(c, sizeof(c), " | mover update hook %d calls %llu driven %llu dt %.4f in %.3f %.3f %.3f r9 %.3f %.3f %.3f drive3 %d",
                  g_hooked3.load() ? 1 : 0, static_cast<unsigned long long>(g_mu_calls.load()), static_cast<unsigned long long>(g_mu_driven.load()),
                  g_mu_dt.load(), g_mu_in[0].load(), g_mu_in[1].load(), g_mu_in[2].load(), g_mu_r9[0].load(), g_mu_r9[1].load(), g_mu_r9[2].load(),
                  g_drive3.load());
    return std::string(b) + c;
}

}

void install() {
    if (!config::get_bool("Debug", "MoveProbe", false)) return;
    const uintptr_t f = anchors::base() + kUpdatePosRva;
    uint8_t head[sizeof(kUpdatePosHead)] = {};
    DWORD64 image = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(static_cast<DWORD64>(f), &image, nullptr);
    if (!raw(f, head, sizeof(head)) || std::memcmp(head, kUpdatePosHead, sizeof(head)) != 0 || !fn || image + fn->BeginAddress != f) {
        log::warn("[move] [Debug] MoveProbe: the collider position step at +%llx is not the v40 code (or no .pdata start): off",
                  static_cast<unsigned long long>(kUpdatePosRva));
        return;
    }
    if (hooks::install("move_probe UpdatePos", reinterpret_cast<void*>(f), &hk_updpos, &o_updpos)) {
        g_hooked = true;
        log::info("[move] [Debug] MoveProbe on (test only): the collider position step +%llx hooked (\"move col auto\", \"move drive\")",
                  static_cast<unsigned long long>(kUpdatePosRva));
    }
    const uintptr_t g = anchors::base() + kMoverVelRva;
    uint8_t head2[sizeof(kMoverVelHead)] = {};
    PRUNTIME_FUNCTION fn2 = RtlLookupFunctionEntry(static_cast<DWORD64>(g), &image, nullptr);
    if (!raw(g, head2, sizeof(head2)) || std::memcmp(head2, kMoverVelHead, sizeof(head2)) != 0 || !fn2 || image + fn2->BeginAddress != g) {
        log::warn("[move] [Debug] MoveProbe: the mover velocity at +%llx is not the v40 code (or no .pdata start): off",
                  static_cast<unsigned long long>(kMoverVelRva));
        return;
    }
    if (hooks::install("move_probe MoverVel", reinterpret_cast<void*>(g), &hk_movervel, &o_movervel)) {
        g_hooked2 = true;
        log::info("[move] [Debug] MoveProbe: the mover velocity +%llx hooked (\"move drive2\")", static_cast<unsigned long long>(kMoverVelRva));
    }
    const uintptr_t u = anchors::base() + kMoverUpdRva;
    if (const char* owner = hooks::hooked_name(reinterpret_cast<void*>(u))) {
        log::info("[move] [Debug] MoveProbe: the mover update +%llx is %s's: \"move drive3\" off", static_cast<unsigned long long>(kMoverUpdRva),
                  owner);
        return;
    }
    uint8_t head3[sizeof(kMoverUpdHead)] = {};
    PRUNTIME_FUNCTION fn3 = RtlLookupFunctionEntry(static_cast<DWORD64>(u), &image, nullptr);
    if (!raw(u, head3, sizeof(head3)) || std::memcmp(head3, kMoverUpdHead, sizeof(head3)) != 0 || !fn3 || image + fn3->BeginAddress != u) {
        log::warn("[move] [Debug] MoveProbe: the mover update at +%llx is not the v40 code (or no .pdata start): off",
                  static_cast<unsigned long long>(kMoverUpdRva));
        return;
    }
    if (hooks::install("move_probe MoverUpdate", reinterpret_cast<void*>(u), &hk_moverupd, &o_moverupd)) {
        g_hooked3 = true;
        log::info("[move] [Debug] MoveProbe: the mover update +%llx hooked (\"move drive3\")", static_cast<unsigned long long>(kMoverUpdRva));
    }
}

std::string command(const std::vector<std::string>& t) {
    const std::string sub = t.size() >= 2 ? t[1] : "actor";
    if (sub == "actor") return actor_text();
    if (sub == "dump") return dump(t);
    if (sub == "poke" && t.size() >= 5) {
        const uintptr_t b = base_of(t[2]);
        if (!b) return "ERROR base " + t[2] + " not found";
        const uintptr_t a = b + static_cast<uintptr_t>(std::strtoull(t[3].c_str(), nullptr, 16));
        return wr<float>(a, std::strtof(t[4].c_str(), nullptr)) ? "written" : "ERROR not writable";
    }
    if (sub == "hwbp") return hwbp(t);
    if (sub == "hits") return hits();
    if (sub == "rec") return rec(t);
    if (sub == "col") {
        if (t.size() >= 3 && t[2] == "auto") {
            const uintptr_t mover = base_of("mover");
            if (!mover) return "ERROR no mover";
            g_col = 0;
            g_find = mover + 0x20;
            g_inner = mover + 0x20;
            for (int i = 0; i < 40 && g_find.load(); ++i) Sleep(25);
            return g_col.load() ? drive_text() : "(collider not stepped yet: move him) " + drive_text();
        }
        if (t.size() >= 3) g_col = static_cast<uintptr_t>(std::strtoull(t[2].c_str(), nullptr, 16));
        return drive_text();
    }
    if (sub == "drive" || sub == "drive2" || sub == "drive3") {
        if (t.size() >= 3 && t[2] == "off") {
            g_driving = false;
            g_drive2 = 0;
            g_drive3 = 0;
            return drive_text();
        }
        if (t.size() >= 5) {
            g_dvx = std::strtof(t[2].c_str(), nullptr);
            g_dvz = std::strtof(t[3].c_str(), nullptr);
            g_drive_until = log::now_ms() + std::atof(t[4].c_str());
            g_driving = sub == "drive";
            g_drive2 = sub == "drive2" ? 1 : 0;
            g_drive3 = sub == "drive3" ? 1 : 0;
        }
        return drive_text();
    }
    return "ERROR usage: move actor | dump | poke | hwbp | hits | rec | col | drive";
}

}
