// karma_control.asi  --  halts / scales karma changes (karma.ini) and logs every karma event.
//
// Built and tested on GTA VI Xbox Series 1.0.2.1 (game_scarlett_master.exe, SizeOfImage 184995840,
// TimeDateStamp 0x6AF783D4) on the larp runner, loaded by VISE as a plain .asi. No version gate:
// every hook checks the exact code bytes it patches instead.
//
// 1. Dumps the karma ("temperament") event table the game builds in memory.
// 2. Hooks the single function every karma change goes through and logs each call:
//    event id, character, amount, score before and after.
// Output: karma_dump.log next to this .asi (bin\plugins\karma_dump.log).
//
// Measured layout (see MODLOG.md):
//   manager   = *(u64*)(base + 0xA94B7A8)
//   config    = *(u64*)(manager + 0x140)
//   config+0x00 u32 groups / +0x08 ptr : map  state -> { +0x08 u32 groups, +0x10 ptr : map event -> 28-byte entry }
//                                        outer group stride 0x190 (16 ctrl + 16 x 24), inner 0x1D0 (16 + 16 x 28)
//   config+0x10 u32 groups / +0x18 ptr : map  event -> 24-byte entry { +0x0C u32 count, +0x10 ptr u32[count] }
//   apply     = base + 0x2848910 (record* rcx, u32 event edx, float amount xmm2), returns nothing
//   record+0x004 u32 character key, +0x140 u32 state, +0x144 float karma, +0x148 u32 condition

#include <windows.h>
#include <share.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdarg>

static const uintptr_t kManagerGlobal = 0xA94B7A8;
static const uintptr_t kApplyRva = 0x2848910;
static const uint8_t kApplyPrologue[19] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, // push r15..rbx
    0x48, 0x81, 0xEC, 0x58, 0x01, 0x00, 0x00                                // sub rsp, 0x158
};

static CRITICAL_SECTION g_logLock;
static FILE* g_log = nullptr;
static uintptr_t g_base = 0;

static void Log(const char* fmt, ...) {
    EnterCriticalSection(&g_logLock);
    if (g_log) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        fprintf(g_log, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        va_list a;
        va_start(a, fmt);
        vfprintf(g_log, fmt, a);
        va_end(a);
        fputc('\n', g_log);
        fflush(g_log);
    }
    LeaveCriticalSection(&g_logLock);
}

static const char* CharName(uint32_t key) {
    if (key == 0x2FE5AF54u) return "Lucia";
    if (key == 0x257E5BACu) return "Jason";
    return "other";
}

// ---------------------------------------------------------------------------
// Find the game image: any loaded PE image that has the karma apply function's exact code at
// kApplyRva. No game-version check: on a build where the code sits elsewhere nothing matches,
// and the plugin logs that and stays out of the way. (Tested on 1.0.2.1 only.)
// ---------------------------------------------------------------------------
static bool HeaderMatches(uintptr_t p) {
    __try {
        auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(p);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000) return false;
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(p + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        if (nt->OptionalHeader.SizeOfImage < kApplyRva + sizeof(kApplyPrologue)) return false;
        return memcmp(reinterpret_cast<void*>(p + kApplyRva), kApplyPrologue, sizeof(kApplyPrologue)) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static uintptr_t FindGameImage() {
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t p = 0x10000;
    while (VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof(mbi)) == sizeof(mbi)) {
        uintptr_t start = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
            (mbi.Type == MEM_IMAGE || mbi.Type == MEM_PRIVATE) && mbi.RegionSize >= 0x1000 &&
            reinterpret_cast<uintptr_t>(mbi.AllocationBase) == start && HeaderMatches(start)) {
            return start;
        }
        uintptr_t next = start + mbi.RegionSize;
        if (next <= p) break;
        p = next;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Table dump (all reads guarded).
// ---------------------------------------------------------------------------
static bool ReadU64(uintptr_t a, uintptr_t* out) {
    __try { *out = *reinterpret_cast<uintptr_t*>(a); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void HexWords(const uint8_t* e, int bytes, char* out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i + 4 <= bytes && n + 40 < cap; i += 4) {
        uint32_t u; float f;
        memcpy(&u, e + i, 4);
        memcpy(&f, e + i, 4);
        n += snprintf(out + n, cap - n, " +%02X=%08X(%g)", i, u, (double)f);
    }
}

template <typename F>
static int WalkMap(uintptr_t groups, uint32_t groupCount, uint32_t stride, uint32_t esize, F fn) {
    int found = 0;
    groupCount &= 0x0FFFFFFF;
    if (!groups || groupCount == 0 || groupCount > 65536) return -1;
    for (uint32_t g = 0; g < groupCount; ++g) {
        const uint8_t* grp = reinterpret_cast<const uint8_t*>(groups + uintptr_t(g) * stride);
        for (int s = 0; s < 16; ++s) {
            if (grp[s] & 0x80) continue; // empty / deleted
            fn(grp + 16 + s * esize);
            ++found;
        }
    }
    return found;
}

static void DumpTablesUnsafe(uintptr_t config) {
    uint32_t outerGroups = *reinterpret_cast<uint32_t*>(config + 0x00);
    uintptr_t outerPtr = *reinterpret_cast<uintptr_t*>(config + 0x08);
    Log("=== map A (state -> event -> 28-byte entry): %u groups at %p", outerGroups, (void*)outerPtr);
    int n = WalkMap(outerPtr, outerGroups, 0x190, 24, [](const uint8_t* e) {
        uint32_t state = *reinterpret_cast<const uint32_t*>(e + 0x00);
        uint32_t innerGroups = *reinterpret_cast<const uint32_t*>(e + 0x08);
        uintptr_t innerPtr = *reinterpret_cast<const uintptr_t*>(e + 0x10);
        Log("state %08X: %u inner groups", state, innerGroups);
        int m = WalkMap(innerPtr, innerGroups, 0x1D0, 28, [state](const uint8_t* ie) {
            char buf[512];
            HexWords(ie, 28, buf, sizeof(buf));
            Log("  A state=%08X event=%08X%s", state, *reinterpret_cast<const uint32_t*>(ie), buf);
        });
        Log("state %08X: %d events", state, m);
    });
    Log("map A: %d states", n);

    uint32_t bGroups = *reinterpret_cast<uint32_t*>(config + 0x10);
    uintptr_t bPtr = *reinterpret_cast<uintptr_t*>(config + 0x18);
    Log("=== map B (event -> condition list): %u groups at %p", bGroups, (void*)bPtr);
    n = WalkMap(bPtr, bGroups, 0x190, 24, [](const uint8_t* e) {
        char buf[512];
        HexWords(e, 24, buf, sizeof(buf));
        uint32_t count = *reinterpret_cast<const uint32_t*>(e + 0x0C);
        const uint32_t* list = *reinterpret_cast<const uint32_t* const*>(e + 0x10);
        char lb[400]; size_t k = 0; lb[0] = 0;
        for (uint32_t i = 0; list && i < count && i < 24 && k + 12 < sizeof(lb); ++i)
            k += snprintf(lb + k, sizeof(lb) - k, " %08X", list[i]);
        Log("  B event=%08X%s list[%u]:%s", *reinterpret_cast<const uint32_t*>(e), buf, count, lb);
    });
    Log("map B: %d events", n);
}

static void DumpTables(uintptr_t config) {
    __try { DumpTablesUnsafe(config); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("!! fault while walking tables (layout differs from expectation)"); }
}

// ---------------------------------------------------------------------------
// Logging hook on apply(record, event, amount).
// ---------------------------------------------------------------------------
typedef void (*ApplyFn)(void* record, uint32_t eventId, float amount);
static ApplyFn g_origApply = nullptr;

// ---------------------------------------------------------------------------
// Settings: karma.ini next to the .asi, re-read whenever the file changes.
//   [karma]  negative_multiplier / positive_multiplier  (default 0 = halt)
//   [events] <event id hex> = <multiplier>               (overrides the above)
// ---------------------------------------------------------------------------
static wchar_t g_iniPath[MAX_PATH];
static volatile float g_negMult = 1.0f;
static volatile float g_posMult = 1.0f;
static volatile bool g_debug = false;
static volatile bool g_hudReroute = true;   // [hud] reroute: flipped changes are sent under an event of the new sign
struct Override { uint32_t id; float mult; };
static Override g_over[1024];
static volatile LONG g_overCount = 0;
static SRWLOCK g_overLock = SRWLOCK_INIT;
static FILETIME g_iniTime = {};

static const char* kDefaultIni =
    "; karma.ini  --  read by karma_control.asi, re-read automatically when you save this file.\r\n"
    "; Every karma change is multiplied before the game applies it.\r\n"
    ";   0 = no change at all, 1 = vanilla, 0.5 = half, 2 = double, -1 = reversed.\r\n"
    "; The in-game Karma menu (Game karma: Normal/Halted/Psycho/Inverted) writes these two lines.\r\n"
    "[karma]\r\n"
    "negative_multiplier=1\r\n"
    "positive_multiplier=1\r\n"
    "\r\n"
    "; Per-event overrides (event id from karma_control.log = multiplier). Example:\r\n"
    "; 483D975D=0\r\n"
    "[events]\r\n"
    "\r\n"
    "; reroute=1: when a multiplier flips a change's sign (Psycho, Inverted, negative overrides), the game is\r\n"
    "; given an event of the new sign, so its on-screen notice matches what happened. 0 = the game's own event.\r\n"
    "[hud]\r\n"
    "reroute=1\r\n"
    "\r\n"
    "; debug=1 also logs the game's whole karma event table on every load and the tier borders.\r\n"
    "[debug]\r\n"
    "debug=0\r\n";

static float ReadFloat(const wchar_t* sec, const wchar_t* key, float def) {
    wchar_t buf[64];
    GetPrivateProfileStringW(sec, key, L"", buf, 64, g_iniPath);
    if (!buf[0]) return def;
    return static_cast<float>(_wtof(buf));
}

static void LoadIni(bool force) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(g_iniPath, GetFileExInfoStandard, &fa)) {
        FILE* f = nullptr;
        if (_wfopen_s(&f, g_iniPath, L"wb") == 0 && f) { fputs(kDefaultIni, f); fclose(f); }
        if (!GetFileAttributesExW(g_iniPath, GetFileExInfoStandard, &fa)) return;
        force = true;
    }
    if (!force && CompareFileTime(&fa.ftLastWriteTime, &g_iniTime) == 0) return;
    g_iniTime = fa.ftLastWriteTime;

    float neg = ReadFloat(L"karma", L"negative_multiplier", 1.0f);
    float pos = ReadFloat(L"karma", L"positive_multiplier", 1.0f);
    g_debug = ReadFloat(L"debug", L"debug", 0.0f) != 0.0f;
    g_hudReroute = ReadFloat(L"hud", L"reroute", 1.0f) != 0.0f;

    static wchar_t keys[32768];
    DWORD n = GetPrivateProfileStringW(L"events", nullptr, L"", keys, 32768, g_iniPath);
    Override tmp[1024]; LONG count = 0;
    for (wchar_t* k = keys; k < keys + n && *k && count < 1024; k += wcslen(k) + 1) {
        wchar_t* end = nullptr;
        unsigned long id = wcstoul(k, &end, 16);
        if (end == k) continue;
        tmp[count].id = static_cast<uint32_t>(id);
        tmp[count].mult = ReadFloat(L"events", k, 1.0f);
        ++count;
    }
    AcquireSRWLockExclusive(&g_overLock);
    g_negMult = neg; g_posMult = pos;
    memcpy(g_over, tmp, sizeof(Override) * count);
    g_overCount = count;
    ReleaseSRWLockExclusive(&g_overLock);
    Log("settings: negative x%g, positive x%g, %ld per-event override(s), notice reroute %s%s", (double)neg, (double)pos, count,
        g_hudReroute ? "on" : "off", g_debug ? ", debug on" : "");
}

static float MultiplierFor(uint32_t eventId, float amount, bool* overridden) {
    AcquireSRWLockShared(&g_overLock);
    float m = amount < 0 ? g_negMult : g_posMult;
    *overridden = false;
    for (LONG i = 0; i < g_overCount; ++i)
        if (g_over[i].id == eventId) { m = g_over[i].mult; *overridden = true; break; }
    ReleaseSRWLockShared(&g_overLock);
    return m;
}

// Events of each sign that apply() is known to take with any amount (the menu's raise/lower path, measured
// session 8). Defined again below for HookSetValue; same values.
static const uint32_t kNoticeNegEvent = 0x483D975D, kNoticePosEvent = 0x8A530A2D;

static void HookApply(void* record, uint32_t eventId, float amountIn) {
    bool overridden = false;
    float mult = MultiplierFor(eventId, amountIn, &overridden);
    float amount = amountIn * mult;
    uint32_t key = 0, state = 0, cond = 0;
    float before = 0.f, after = 0.f;
    bool ok = false;
    __try {
        auto r = reinterpret_cast<uint8_t*>(record);
        key = *reinterpret_cast<uint32_t*>(r + 0x004);
        state = *reinterpret_cast<uint32_t*>(r + 0x140);
        before = *reinterpret_cast<float*>(r + 0x144);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}

    // apply() builds the on-screen notice from the event id (its flags and per-state data), not only from the
    // amount (read from 0x2848C3D-0x2848C8C). So a change whose sign the multiplier flipped is sent under an
    // event of the new sign; otherwise the notice keeps the game's original sign.
    uint32_t sendEvent = eventId;
    bool flipped = amountIn != 0.0f && amount != 0.0f && ((amount > 0.0f) != (amountIn > 0.0f));
    if (flipped && g_hudReroute) sendEvent = amount > 0.0f ? kNoticePosEvent : kNoticeNegEvent;

    g_origApply(record, sendEvent, amount);

    if (ok) {
        __try {
            auto r = reinterpret_cast<uint8_t*>(record);
            after = *reinterpret_cast<float*>(r + 0x144);
            cond = *reinterpret_cast<uint32_t*>(r + 0x148);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        Log("EVENT %08X  %s(%08X) state=%08X game_amount=%g x%g%s -> applied=%g  karma %.3f -> %.3f  cond=%u%s",
            eventId, CharName(key), key, state, (double)amountIn, (double)mult, overridden ? " (override)" : "",
            (double)amount, (double)before, (double)after, cond,
            (mult == 0.0f && after != before) ? "  !! CHANGED ANYWAY" : "");
        if (sendEvent != eventId) Log("  notice: sign flipped, sent to the game as event %08X", sendEvent);
    } else {
        Log("EVENT %08X  record=%p (unreadable) game_amount=%g x%g", eventId, record, (double)amountIn, (double)mult);
    }
}

static bool InstallJmpHook(const char* name, uintptr_t rva, const uint8_t* prologue, size_t len, void* detour, void** orig) {
    uint8_t* target = reinterpret_cast<uint8_t*>(g_base + rva);
    if (len < 14 || memcmp(target, prologue, len) != 0) {
        char buf[128]; size_t n = 0;
        for (size_t i = 0; i < len && i < 24; ++i) n += snprintf(buf + n, sizeof(buf) - n, "%02X ", target[i]);
        Log("!! %s prologue differs, NOT hooking. found: %s", name, buf);
        return false;
    }
    // Trampoline: the original whole instructions (no rip-relative ones), then jmp back.
    uint8_t* tramp = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) { Log("!! VirtualAlloc failed"); return false; }
    memcpy(tramp, prologue, len);
    uint8_t* j = tramp + len;
    j[0] = 0xFF; j[1] = 0x25; *reinterpret_cast<uint32_t*>(j + 2) = 0;          // jmp [rip+0]
    *reinterpret_cast<uint64_t*>(j + 6) = reinterpret_cast<uint64_t>(target + len);
    *orig = tramp;

    uint8_t patch[14];
    patch[0] = 0xFF; patch[1] = 0x25; *reinterpret_cast<uint32_t*>(patch + 2) = 0;
    *reinterpret_cast<uint64_t*>(patch + 6) = reinterpret_cast<uint64_t>(detour);

    DWORD old;
    if (!VirtualProtect(target, sizeof(patch), PAGE_EXECUTE_READWRITE, &old)) { Log("!! VirtualProtect failed"); return false; }
    memcpy(target, patch, sizeof(patch));
    VirtualProtect(target, sizeof(patch), old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, sizeof(patch));
    Log("hooked %s at %p (rva 0x%llX)", name, target, (unsigned long long)rva);
    return true;
}

// ---------------------------------------------------------------------------
// Mod karma change through the game's own path.
// The karma_adjust.luau script calls _SET_STORY_CHARACTER_TEMPERAMENT_VALUE with
// value + 1000 (a value the game itself never sets: it stays within -100..+100).
// The setter's implementation (rva 0x450FB70, (u32 key, float value), a bare store) is hooked:
// a marked call is turned into a karma event through apply (bypassing the halt multiplier), so
// the game applies it the way it applies its own events. Unmarked calls run unchanged.
// ---------------------------------------------------------------------------
static const uintptr_t kSetValueRva = 0x450FB70;
static const uint8_t kSetValuePrologue[14] = {
    0x48, 0x83, 0xEC, 0x38,                         // sub rsp, 0x38
    0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20,             // vmovaps [rsp+0x20], xmm6
    0xC5, 0xF8, 0x28, 0xF1                          // vmovaps xmm6, xmm1
};
static const uintptr_t kRecordLookupRva = 0x1B36C20; // (u32 key) -> record*
static const float kModMarker = 1000.0f;
// Events used to carry mod changes. Both have flag field +0x10 = 0, so the game's
// level-based adjustment passes the amount through unchanged (read from 0x2848CB0).
static const uint32_t kNegEvent = 0x483D975D; // table -2, fired by the game in sessions 4 and 5
static const uint32_t kPosEvent = 0x8A530A2D; // table +1, flags 0; never seen firing (unknown action)

typedef void (*SetValueFn)(uint32_t key, float value);
static SetValueFn g_origSetValue = nullptr;

// DIAGNOSTIC: ask the game's level function (rva 0x51CCC70, float karma -> int level) where the
// level changes, once, on the game thread (inside the first mod request).
static void LogLevelThresholds() {
    static bool done = false;
    if (done) return;
    done = true;
    auto levelOf = reinterpret_cast<int (*)(float)>(g_base + 0x51CCC70);
    int prev = levelOf(-100.0f);
    Log("LEVELS: at -100.00 level %d", prev);
    for (int i = -4000; i <= 400; ++i) { // -100.00 .. +10.00 in 0.025 steps
        float v = i * 0.025f;
        int l = levelOf(v);
        if (l != prev) { Log("LEVELS: from %.3f level %d (was %d)", (double)v, l, prev); prev = l; }
    }
    Log("LEVELS: done");
}

// Mode switch from the menu: setter called with 5000 + mode.
//   0 = halt (losses x0, gains x0), 1 = vanilla (x1, x1), 2 = psycho (losses x-1: every crime
//   raises karma by what it would have cost; gains x1), 3 = inverted (losses x-1, gains x-1:
//   crimes raise karma, good deeds lower it).
// Written into karma.ini [karma] so it persists and the ini watcher picks it up; [events] untouched.
static void SetMode(int mode) {
    const wchar_t* neg = L"0";
    const wchar_t* pos = L"0";
    const char* name = "halt (losses x0, gains x0)";
    if (mode == 1) { neg = L"1"; pos = L"1"; name = "vanilla (x1, x1)"; }
    else if (mode == 2) { neg = L"-1"; pos = L"1"; name = "psycho (losses x-1, gains x1)"; }
    else if (mode == 3) { neg = L"-1"; pos = L"-1"; name = "inverted (losses x-1, gains x-1)"; }
    WritePrivateProfileStringW(L"karma", L"negative_multiplier", neg, g_iniPath);
    WritePrivateProfileStringW(L"karma", L"positive_multiplier", pos, g_iniPath);
    Log("menu switch: %s", name);
    LoadIni(true);
}

static void HookSetValue(uint32_t key, float value) {
    if (value < kModMarker - 500.0f) { g_origSetValue(key, value); return; } // the game's own call
    if (value >= 4500.0f) { SetMode(static_cast<int>(value - 5000.0f + 0.5f)); return; }
    if (g_debug) LogLevelThresholds();
    float target = value - kModMarker;
    if (target < -100.0f) target = -100.0f;
    if (target > 100.0f) target = 100.0f;
    auto lookup = reinterpret_cast<void* (*)(uint32_t)>(g_base + kRecordLookupRva);
    void* record = lookup(key);
    if (!record) { Log("MOD %s(%08X): no karma record, nothing changed", CharName(key), key); return; }
    float* karma = reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(record) + 0x144);
    float before = *karma;
    float delta = target - before;
    if (delta == 0.0f) return;
    uint32_t ev = delta > 0 ? kPosEvent : kNegEvent;
    g_origApply(record, ev, delta); // straight to the game's apply, not through the halt
    float after = *karma;
    Log("MOD %s(%08X): asked %.3f, via event %08X amount %+g: karma %.3f -> %.3f%s", CharName(key), key, target, ev,
        (double)delta, (double)before, (double)after, after == before ? "  !! game refused (no change)" : "");
}

// ---------------------------------------------------------------------------
// DIAGNOSTIC: log every condition change made by the game's scripts.
// _SET_STORY_CHARACTER_TEMPERAMENT_CONDITION's implementation (rva 0x450FBE0, 29 bytes, one
// caller: the native handler) is (u32 key, u32 condition): look up the record, store
// condition at +0x148. It is replaced whole by a copy that does the same store and logs it.
// ---------------------------------------------------------------------------
static const uintptr_t kSetConditionRva = 0x450FBE0;
static const uint8_t kSetConditionBody[29] = {
    0x56, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xD6, 0xE8, 0x34, 0x70, 0x62, 0xFD, 0x48, 0x85, 0xC0,
    0x74, 0x06, 0x89, 0xB0, 0x48, 0x01, 0x00, 0x00, 0x48, 0x83, 0xC4, 0x20, 0x5E, 0xC3
};

static void HookSetCondition(uint32_t key, uint32_t condition) {
    auto lookup = reinterpret_cast<void* (*)(uint32_t)>(g_base + kRecordLookupRva);
    void* record = lookup(key);
    if (!record) { Log("COND %s(%08X): set %u but no record", CharName(key), key, condition); return; }
    auto r = reinterpret_cast<uint8_t*>(record);
    uint32_t old = *reinterpret_cast<uint32_t*>(r + 0x148);
    *reinterpret_cast<uint32_t*>(r + 0x148) = condition; // the original's only effect
    if (old != condition)
        Log("COND %s(%08X): condition %u -> %u  (karma %.3f, state %08X)", CharName(key), key, old, condition,
            (double)*reinterpret_cast<float*>(r + 0x144), *reinterpret_cast<uint32_t*>(r + 0x140));
}

// The checked body contains "call rva 0x1B36C20" (E8 34 70 62 FD at +7), so a match also proves
// the record lookup that HookSetValue and HookSetCondition call is where kRecordLookupRva says.
static bool g_lookupVerified = false;

static void InstallConditionHook() {
    uint8_t* target = reinterpret_cast<uint8_t*>(g_base + kSetConditionRva);
    if (memcmp(target, kSetConditionBody, sizeof(kSetConditionBody)) != 0) {
        Log("!! set_condition body differs, NOT hooking (menu changes disabled)");
        return;
    }
    g_lookupVerified = true;
    uint8_t patch[14];
    patch[0] = 0xFF; patch[1] = 0x25; *reinterpret_cast<uint32_t*>(patch + 2) = 0;
    *reinterpret_cast<uint64_t*>(patch + 6) = reinterpret_cast<uint64_t>(&HookSetCondition);
    DWORD old;
    if (!VirtualProtect(target, sizeof(patch), PAGE_EXECUTE_READWRITE, &old)) { Log("!! VirtualProtect failed"); return; }
    memcpy(target, patch, sizeof(patch));
    VirtualProtect(target, sizeof(patch), old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, sizeof(patch));
    Log("hooked set_condition at %p (rva 0x%llX), logging only", target, (unsigned long long)kSetConditionRva);
}

static void InstallHooks() {
    InstallJmpHook("apply", kApplyRva, kApplyPrologue, sizeof(kApplyPrologue), reinterpret_cast<void*>(&HookApply),
                   reinterpret_cast<void**>(&g_origApply));
    InstallConditionHook(); // first: it verifies the record lookup address
    if (g_origApply && g_lookupVerified)
        InstallJmpHook("set_value", kSetValueRva, kSetValuePrologue, sizeof(kSetValuePrologue),
                       reinterpret_cast<void*>(&HookSetValue), reinterpret_cast<void**>(&g_origSetValue));
}

// ---------------------------------------------------------------------------
static DWORD WINAPI Worker(LPVOID) {
    LoadIni(true); // before the hook goes in
    for (int i = 0; i < 600 && !g_base; ++i) { g_base = FindGameImage(); if (!g_base) Sleep(500); }
    if (!g_base) { Log("!! karma code not found in any loaded image (different game build?), mod inactive"); return 0; }
    Log("game image at %p", (void*)g_base);
    InstallHooks();

    // Wait for the karma config to exist (it is built during load), then dump; dump again
    // if the config pointer changes (e.g. a new session / save load).
    uintptr_t lastConfig = 0;
    for (;;) {
        uintptr_t manager = 0, config = 0;
        if (ReadU64(g_base + kManagerGlobal, &manager) && manager && ReadU64(manager + 0x140, &config) && config &&
            config != lastConfig) {
            Sleep(2000); // let it finish building
            Log("manager=%p config=%p", (void*)manager, (void*)config);
            if (g_debug) DumpTables(config);
            lastConfig = config;
        }
        LoadIni(false);
        Sleep(1000);
    }
}

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(mod);
        InitializeCriticalSection(&g_logLock);
        wchar_t path[MAX_PATH];
        DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
        while (n && path[n - 1] != L'\\') --n;
        path[n] = 0;
        wcscpy_s(g_iniPath, path);
        wcscat_s(g_iniPath, L"karma.ini");
        wcscat_s(path, L"karma_control.log");
        g_log = _wfsopen(path, L"w", _SH_DENYWR);   // readers allowed while the game runs
        Log("karma_control loaded");
        HANDLE h = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    }
    return TRUE;
}
