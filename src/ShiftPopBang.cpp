#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstdarg>

// ViceHook bridge imports
extern "C" {
    uintptr_t getGameBase();
    void logLine(const char* text);
    void unloadHandlerRegister(HMODULE module, void (*handler)());
    void scriptRegister(HMODULE module, void (*entry)());
    void scriptWait(DWORD ms);
}

namespace {

constexpr const char* kPluginVersion = "1.1.0";

// JOAAT32 event & parameter hashes (Xbox Series build 1.0.2.1)
constexpr uint32_t kHashOverrun     = 0xD09AE492u; // native exhaust pop+flame (overrun) event
constexpr uint32_t kHashIntensity   = 0xEFCD993Du; // "intensity"
constexpr uint32_t kHashAttr9D36    = 0x9D36F59Du; // compatible exhaust mod vehicle attribute

// audIfSound gate variable hashes inside the native 0xD09AE492 sound graph
constexpr uint32_t kVarHeatWarmup   = 0x37B8B90Du; // 0x0012B24B: throttle-hold warmup (+0x220, >= 0.25)
constexpr uint32_t kVarPopRng       = 0xE326FBEAu; // random roll shared by the 3 RNG gates below
constexpr uint32_t kRhsMasterPop    = 0xE0028230u; // 0x00121F32: T=0x00121F34 (pop+flame), F=0x00121F35 (silent)
constexpr uint32_t kRhsBranchFlame  = 0x56048C52u; // 0x00121F3B: T=0x00121F3D (2-wave pop+flame), F=0x00121F3E
constexpr uint32_t kRhsSubGate6F    = 0x19058B34u; // 0x00121F6F: T=0x00121F67, F=0x00121F35 (silent)
constexpr uint32_t kVarLiveRpm      = 0x8CD001B8u; // 0x00121F36: live RPM (+0x240)
constexpr uint32_t kVarCurGear      = 0x904A5126u; // 0x00121F69: current gear (T=NULL_SOUND)
constexpr uint32_t kHashNullSound   = 0x00100003u; // silent / NULL_SOUND

// RVAs verified on Xbox Series build 1.0.2.1 (COFF timestamp 0x6AF783D4)
constexpr uintptr_t kRvaUpdateShifts    = 0x00837590u;
constexpr uintptr_t kRvaDispatchEvent   = 0x008407B0u; // called directly (no hook needed)
constexpr uintptr_t kRvaIfEvalCond      = 0x00C3D200u;
constexpr uintptr_t kRvaCheckFlag837B30 = 0x00837B30u;
constexpr uintptr_t kRvaGetVehFloatAttr = 0x0506CC20u;
constexpr uintptr_t kRvaHasEffectBank   = 0x04E66270u;
constexpr uintptr_t kRvaParamInit       = 0x052B3070u;
constexpr uintptr_t kRvaParamSetFloat   = 0x0544B920u;
constexpr uintptr_t kRvaParamDtor       = 0x04DE1380u;
constexpr uintptr_t kRvaFbCtxInit       = 0x05231BA0u;
constexpr uintptr_t kRvaGetVehDef       = 0x04DA3240u;
constexpr uintptr_t kRvaFbLookup        = 0x04E681A0u;
constexpr uintptr_t kRvaFbCheck         = 0x032EAC00u;

constexpr size_t kPatchLen17 = 17;
constexpr size_t kPatchLen18 = 18;

constexpr uint8_t kExpectedUpdateShifts[kPatchLen17] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x81, 0xEC, 0x30, 0x04, 0x00, 0x00
};
constexpr uint8_t kExpectedDispatchEvent[kPatchLen17] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x81, 0xEC, 0xF0, 0x03, 0x00, 0x00
};
constexpr uint8_t kExpectedIfEvalCond[kPatchLen18] = {
    0x56, 0x48, 0x83, 0xEC, 0x30,
    0xC5, 0xF9, 0x7F, 0x74, 0x24, 0x20,
    0x48, 0x8B, 0x91, 0x00, 0x01, 0x00, 0x00
};
constexpr uint8_t kExpectedFlag837B30[4] = { 0x48, 0x83, 0xEC, 0x28 };

using FnUpdateShifts    = void(__fastcall*)(uint8_t* self);
using FnDispatchEvent   = void(__fastcall*)(uint8_t* self, uint32_t event_hash, void* params);
using FnIfEvalCond      = void(__fastcall*)(uint8_t* if_snd);
using FnCheckFlag837B30 = uint8_t(__fastcall*)(uint8_t* veh);
using FnGetVehFloatAttr = float(__fastcall*)(uint16_t attr_idx, uint32_t hash, float def_val);
using FnHasEffectBank   = uint32_t(__fastcall*)(uint32_t bank_handle);
using FnParamInit       = void(__fastcall*)(void* params);
using FnParamSetFloat   = uint8_t(__fastcall*)(void* params, uint32_t hash, float val, uint8_t reject_inf);
using FnParamDtor       = void(__fastcall*)(void* dtor_field);
using FnFbCtxInit       = void(__fastcall*)(void* ctx);
using FnGetVehDef       = uint8_t*(__fastcall*)(uint8_t* veh);
using FnFbLookup        = uint8_t(__fastcall*)(uint32_t def_id, void* ctx);
using FnFbCheck         = uint8_t(__fastcall*)(void* comp);

struct Config {
    char     mode[24] = "realistic"; // realistic | subtle | aggressive | custom
    bool     enabled = true;
    bool     upshift = true;
    bool     downshift = true;
    uint32_t event_hash = kHashOverrun;
    float    intensity = 1.0f;
    bool     override_intensity = true;

    // RPM/throttle thresholds, gear filter & probabilities (evaluated at shift time)
    float    upshift_min_rpm = 0.55f;
    float    upshift_min_throttle = 0.50f;
    float    upshift_high_rpm = 0.72f;
    uint32_t upshift_low_chance_pct = 25;
    uint32_t upshift_high_chance_pct = 65;

    float    downshift_min_rpm = 0.55f;
    float    downshift_high_rpm = 0.65f;
    uint32_t downshift_low_chance_pct = 50;
    uint32_t downshift_high_chance_pct = 85;
    int32_t  downshift_min_gear = 1; // 1 = allow 2->1; 2 = skip 2->1

    // Delays & cooldowns (non-blocking)
    uint32_t upshift_delay_ms = 0;
    uint32_t downshift_delay_ms = 150;
    uint32_t multi_shift_delay_ms = 180;
    uint32_t rapid_shift_window_ms = 450;
    bool     reschedule_on_rapid = true;
    uint32_t upshift_cooldown_ms = 250;
    uint32_t downshift_cooldown_ms = 700;
    uint32_t min_cooldown_ms = 35;
    bool     bypass_internal_cooldown = true;

    // Native sound graph gate control (bypasses opaque native RNG so INI decides cleanly)
    bool     force_every_pop = true;
    bool     ignore_min_rpm = true;

    // Vehicle filter & debug
    uint32_t require_mask = 1;
    bool     force_all_vehicles = false;
    bool     log_shifts = false;
};

struct InlineHook {
    uint8_t* target = nullptr;
    uint8_t* trampoline = nullptr;
    uint8_t  original[32] = {};
    size_t   patch_len = 0;
    bool     installed = false;
};

struct TrackEntry {
    uintptr_t key = 0;
    int8_t    last_gear = 0;
    uint64_t  last_fire_ms = 0;
    uint64_t  last_shift_ms = 0;
    uint64_t  last_seen_ms = 0;
    bool      pending = false;
    bool      pending_is_up = false;
    bool      pending_is_rapid = false;
    int8_t    pending_prev_gear = 0;
    int8_t    pending_cur_gear = 0;
    uint32_t  pending_delay_ms = 0;
    float     pending_rpm = 0.0f;
    float     pending_thr = 0.0f;
    uint64_t  pending_fire_at_ms = 0;
};

struct FireContext {
    bool     active = false;
    uint32_t forced_count = 0;
};

struct InFlightGuard {
    volatile LONG* counter;
    explicit InFlightGuard(volatile LONG* c) : counter(c) { InterlockedIncrement(counter); }
    ~InFlightGuard() { InterlockedDecrement(counter); }
};

constexpr size_t kMaxTrackEntries = 128;

HMODULE               g_module = nullptr;
Config                g_cfg;
wchar_t               g_ini_path[MAX_PATH] = {};
wchar_t               g_log_path[MAX_PATH] = {};
FILETIME              g_ini_mtime = {};
uint64_t              g_last_ini_check_ms = 0;
CRITICAL_SECTION      g_log_cs;
bool                  g_log_cs_init = false;
SRWLOCK               g_track_lock = SRWLOCK_INIT;
TrackEntry            g_track[kMaxTrackEntries] = {};
volatile LONG         g_rng_state = 0x5A3C1E79;

InlineHook            g_hook_update;
InlineHook            g_hook_if_eval;
volatile LONG         g_installed = 0;
volatile LONG         g_in_flight = 0;

thread_local FireContext g_fire_ctx;

FnUpdateShifts        g_orig_update = nullptr;
FnDispatchEvent       g_fn_dispatch = nullptr;
FnIfEvalCond          g_orig_if_eval = nullptr;
FnCheckFlag837B30     g_fn_flag_837b30 = nullptr;
FnGetVehFloatAttr     g_fn_get_attr = nullptr;
FnHasEffectBank       g_fn_has_bank = nullptr;
FnParamInit           g_fn_param_init = nullptr;
FnParamSetFloat       g_fn_param_set_f = nullptr;
FnParamDtor           g_fn_param_dtor = nullptr;
FnFbCtxInit           g_fn_fb_init = nullptr;
FnGetVehDef           g_fn_get_veh_def = nullptr;
FnFbLookup            g_fn_fb_lookup = nullptr;
FnFbCheck             g_fn_fb_check = nullptr;

uint32_t NextRoll100() {
    LONG old_v, new_v;
    do {
        old_v = g_rng_state;
        uint32_t x = static_cast<uint32_t>(old_v);
        if (x == 0) x = static_cast<uint32_t>(GetTickCount());
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        new_v = static_cast<LONG>(x);
    } while (InterlockedCompareExchange(&g_rng_state, new_v, old_v) != old_v);
    return static_cast<uint32_t>(new_v) % 100u;
}

uint32_t ClampPct(int v) {
    if (v <= 0) return 0u;
    if (v >= 100) return 100u;
    return static_cast<uint32_t>(v);
}

void WriteLogEx(bool to_vise, bool to_file, const char* fmt, ...) {
    if (!to_vise && !to_file) return;
    char buf[512];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n <= 0) return;
    if (to_vise) {
        char prefixed[560];
        snprintf(prefixed, sizeof(prefixed), "[ShiftPopBang] %s", buf);
        logLine(prefixed);
    }
    if (!to_file || !g_log_cs_init || g_log_path[0] == L'\0') return;
    EnterCriticalSection(&g_log_cs);
    HANDLE h = CreateFileW(g_log_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char ts[32];
        int tn = snprintf(ts, sizeof(ts), "%02u:%02u:%02u.%03u ",
                          st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        DWORD written = 0;
        WriteFile(h, ts, static_cast<DWORD>(tn), &written, nullptr);
        WriteFile(h, buf, static_cast<DWORD>(strlen(buf)), &written, nullptr);
        WriteFile(h, "\r\n", 2, &written, nullptr);
        CloseHandle(h);
    }
    LeaveCriticalSection(&g_log_cs);
}

#define LogInfo(...) WriteLogEx(true, g_cfg.log_shifts, __VA_ARGS__)
#define LogDebug(...) WriteLogEx(false, true, __VA_ARGS__)

void BuildPaths() {
    wchar_t mod_path[MAX_PATH] = {};
    if (!GetModuleFileNameW(g_module, mod_path, MAX_PATH)) return;
    wchar_t* slash = wcsrchr(mod_path, L'\\');
    if (slash) *(slash + 1) = L'\0';
    swprintf_s(g_ini_path, L"%sShiftPopBang.ini", mod_path);
    swprintf_s(g_log_path, L"%sShiftPopBang.log", mod_path);
}

uint32_t ReadIniU32(const wchar_t* key, uint32_t def_val) {
    wchar_t def_str[32], out[64];
    swprintf_s(def_str, L"0x%X", def_val);
    GetPrivateProfileStringW(L"ShiftPopBang", key, def_str, out, 64, g_ini_path);
    wchar_t* end = nullptr;
    unsigned long v = wcstoul(out, &end, 0);
    return (end != out) ? static_cast<uint32_t>(v) : def_val;
}

float ReadIniFloat(const wchar_t* key, float def_val) {
    wchar_t def_str[32], out[64];
    swprintf_s(def_str, L"%.3f", def_val);
    GetPrivateProfileStringW(L"ShiftPopBang", key, def_str, out, 64, g_ini_path);
    wchar_t* end = nullptr;
    double v = wcstod(out, &end);
    return (end != out) ? static_cast<float>(v) : def_val;
}

void ApplyPreset(Config& cfg, const char* name) {
    if (_stricmp(name, "subtle") == 0) {
        strcpy_s(cfg.mode, "subtle");
        cfg.upshift_min_rpm           = 0.65f;
        cfg.upshift_min_throttle      = 0.70f;
        cfg.upshift_high_rpm          = 0.78f;
        cfg.upshift_low_chance_pct    = 15;
        cfg.upshift_high_chance_pct   = 40;
        cfg.downshift_min_rpm         = 0.60f;
        cfg.downshift_high_rpm        = 0.72f;
        cfg.downshift_low_chance_pct  = 25;
        cfg.downshift_high_chance_pct = 55;
        cfg.downshift_min_gear        = 2;
        cfg.upshift_delay_ms          = 0;
        cfg.downshift_delay_ms        = 160;
        cfg.multi_shift_delay_ms      = 200;
        cfg.rapid_shift_window_ms     = 500;
        cfg.reschedule_on_rapid       = true;
        cfg.upshift_cooldown_ms       = 400;
        cfg.downshift_cooldown_ms     = 900;
    } else if (_stricmp(name, "aggressive") == 0) {
        strcpy_s(cfg.mode, "aggressive");
        cfg.upshift_min_rpm           = 0.0f;
        cfg.upshift_min_throttle      = 0.0f;
        cfg.upshift_high_rpm          = 0.0f;
        cfg.upshift_low_chance_pct    = 100;
        cfg.upshift_high_chance_pct   = 100;
        cfg.downshift_min_rpm         = 0.0f;
        cfg.downshift_high_rpm        = 0.0f;
        cfg.downshift_low_chance_pct  = 100;
        cfg.downshift_high_chance_pct = 100;
        cfg.downshift_min_gear        = 1;
        cfg.upshift_delay_ms          = 0;
        cfg.downshift_delay_ms        = 80;
        cfg.multi_shift_delay_ms      = 120;
        cfg.rapid_shift_window_ms     = 400;
        cfg.reschedule_on_rapid       = true;
        cfg.upshift_cooldown_ms       = 80;
        cfg.downshift_cooldown_ms     = 300;
    } else {
        strcpy_s(cfg.mode, "realistic");
        cfg.upshift_min_rpm           = 0.55f;
        cfg.upshift_min_throttle      = 0.50f;
        cfg.upshift_high_rpm          = 0.72f;
        cfg.upshift_low_chance_pct    = 25;
        cfg.upshift_high_chance_pct   = 65;
        cfg.downshift_min_rpm         = 0.55f;
        cfg.downshift_high_rpm        = 0.65f;
        cfg.downshift_low_chance_pct  = 50;
        cfg.downshift_high_chance_pct = 85;
        cfg.downshift_min_gear        = 1;
        cfg.upshift_delay_ms          = 0;
        cfg.downshift_delay_ms        = 150;
        cfg.multi_shift_delay_ms      = 180;
        cfg.rapid_shift_window_ms     = 450;
        cfg.reschedule_on_rapid       = true;
        cfg.upshift_cooldown_ms       = 250;
        cfg.downshift_cooldown_ms     = 700;
    }
}

void LoadConfig() {
    g_cfg.enabled            = GetPrivateProfileIntW(L"ShiftPopBang", L"Enabled", 1, g_ini_path) != 0;
    g_cfg.upshift            = GetPrivateProfileIntW(L"ShiftPopBang", L"Upshift", 1, g_ini_path) != 0;
    g_cfg.downshift          = GetPrivateProfileIntW(L"ShiftPopBang", L"Downshift", 1, g_ini_path) != 0;
    g_cfg.event_hash         = ReadIniU32(L"EventHash", kHashOverrun);
    g_cfg.intensity          = ReadIniFloat(L"Intensity", 1.0f);
    g_cfg.override_intensity = GetPrivateProfileIntW(L"ShiftPopBang", L"OverrideIntensity", 1, g_ini_path) != 0;

    wchar_t mode_w[32] = {};
    GetPrivateProfileStringW(L"ShiftPopBang", L"Mode", L"realistic", mode_w, 32, g_ini_path);
    char mode_a[32] = {};
    WideCharToMultiByte(CP_ACP, 0, mode_w, -1, mode_a, sizeof(mode_a), nullptr, nullptr);

    if (_stricmp(mode_a, "custom") == 0) {
        strcpy_s(g_cfg.mode, "custom");
        g_cfg.upshift_min_rpm           = ReadIniFloat(L"UpshiftMinRpm", 0.55f);
        g_cfg.upshift_min_throttle      = ReadIniFloat(L"UpshiftMinThrottle", 0.50f);
        g_cfg.upshift_high_rpm          = ReadIniFloat(L"UpshiftHighRpm", 0.72f);
        g_cfg.upshift_low_chance_pct    = ClampPct(static_cast<int>(GetPrivateProfileIntW(L"ShiftPopBang", L"UpshiftLowChancePercent", 25, g_ini_path)));
        g_cfg.upshift_high_chance_pct   = ClampPct(static_cast<int>(GetPrivateProfileIntW(L"ShiftPopBang", L"UpshiftHighChancePercent", 65, g_ini_path)));

        g_cfg.downshift_min_rpm         = ReadIniFloat(L"DownshiftMinRpm", 0.55f);
        g_cfg.downshift_high_rpm        = ReadIniFloat(L"DownshiftHighRpm", 0.65f);
        g_cfg.downshift_low_chance_pct  = ClampPct(static_cast<int>(GetPrivateProfileIntW(L"ShiftPopBang", L"DownshiftLowChancePercent", 50, g_ini_path)));
        g_cfg.downshift_high_chance_pct = ClampPct(static_cast<int>(GetPrivateProfileIntW(L"ShiftPopBang", L"DownshiftHighChancePercent", 85, g_ini_path)));
        g_cfg.downshift_min_gear        = static_cast<int32_t>(GetPrivateProfileIntW(L"ShiftPopBang", L"DownshiftMinGear", 1, g_ini_path));
        if (g_cfg.downshift_min_gear < 1) g_cfg.downshift_min_gear = 1;

        g_cfg.upshift_delay_ms          = static_cast<uint32_t>(GetPrivateProfileIntW(L"ShiftPopBang", L"UpshiftDelayMs", 0, g_ini_path));
        g_cfg.downshift_delay_ms        = static_cast<uint32_t>(GetPrivateProfileIntW(L"ShiftPopBang", L"DownshiftDelayMs", 150, g_ini_path));
        g_cfg.multi_shift_delay_ms      = static_cast<uint32_t>(GetPrivateProfileIntW(L"ShiftPopBang", L"MultiShiftDelayMs", 180, g_ini_path));
        g_cfg.rapid_shift_window_ms     = static_cast<uint32_t>(GetPrivateProfileIntW(L"ShiftPopBang", L"RapidShiftWindowMs", 450, g_ini_path));
        g_cfg.reschedule_on_rapid       = GetPrivateProfileIntW(L"ShiftPopBang", L"RescheduleOnRapidShift", 1, g_ini_path) != 0;
        g_cfg.upshift_cooldown_ms       = static_cast<uint32_t>(GetPrivateProfileIntW(L"ShiftPopBang", L"UpshiftCooldownMs", 250, g_ini_path));
        g_cfg.downshift_cooldown_ms     = static_cast<uint32_t>(GetPrivateProfileIntW(L"ShiftPopBang", L"DownshiftCooldownMs", 700, g_ini_path));
    } else {
        ApplyPreset(g_cfg, mode_a);
    }

    g_cfg.min_cooldown_ms          = static_cast<uint32_t>(GetPrivateProfileIntW(L"ShiftPopBang", L"MinCooldownMs", 35, g_ini_path));
    g_cfg.bypass_internal_cooldown = GetPrivateProfileIntW(L"ShiftPopBang", L"BypassInternalCooldown", 1, g_ini_path) != 0;
    g_cfg.force_every_pop          = GetPrivateProfileIntW(L"ShiftPopBang", L"ForceEveryPop", 1, g_ini_path) != 0;
    g_cfg.ignore_min_rpm           = GetPrivateProfileIntW(L"ShiftPopBang", L"IgnoreMinRpm", 1, g_ini_path) != 0;
    g_cfg.require_mask             = ReadIniU32(L"RequireMask", 1);
    g_cfg.force_all_vehicles       = GetPrivateProfileIntW(L"ShiftPopBang", L"ForceAllVehicles", 0, g_ini_path) != 0;
    g_cfg.log_shifts               = GetPrivateProfileIntW(L"ShiftPopBang", L"LogShifts", 0, g_ini_path) != 0;
}

void MaybeReloadConfig() {
    uint64_t now = GetTickCount64();
    if (now - g_last_ini_check_ms < 1000) return;
    g_last_ini_check_ms = now;
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (!GetFileAttributesExW(g_ini_path, GetFileExInfoStandard, &fad)) return;
    if (CompareFileTime(&fad.ftLastWriteTime, &g_ini_mtime) == 0) return;
    g_ini_mtime = fad.ftLastWriteTime;
    LoadConfig();
    LogInfo("INI reloaded: mode=%s evt=0x%08X up(rpm>=%.2f/%.2f thr>=%.2f ch=%u/%u%% cd=%u) dn(rpm>=%.2f/%.2f g>=%d ch=%u/%u%% dly=%u/%u cd=%u)",
            g_cfg.mode, g_cfg.event_hash,
            g_cfg.upshift_min_rpm, g_cfg.upshift_high_rpm, g_cfg.upshift_min_throttle,
            g_cfg.upshift_low_chance_pct, g_cfg.upshift_high_chance_pct, g_cfg.upshift_cooldown_ms,
            g_cfg.downshift_min_rpm, g_cfg.downshift_high_rpm, g_cfg.downshift_min_gear,
            g_cfg.downshift_low_chance_pct, g_cfg.downshift_high_chance_pct,
            g_cfg.downshift_delay_ms, g_cfg.multi_shift_delay_ms, g_cfg.downshift_cooldown_ms);
}

void WriteAbsJump(uint8_t* dst, uintptr_t addr, size_t total_len) {
    dst[0] = 0xFF; dst[1] = 0x25;
    *reinterpret_cast<uint32_t*>(dst + 2) = 0;
    *reinterpret_cast<uint64_t*>(dst + 6) = static_cast<uint64_t>(addr);
    for (size_t i = 14; i < total_len; ++i) dst[i] = 0x90;
}

bool InstallHook(InlineHook& hk, uint8_t* target, const uint8_t* expected, size_t len, void* detour, const char* name) {
    if (hk.installed) return true;
    if (memcmp(target, expected, len) != 0) {
        LogInfo("ERROR: prologue mismatch for %s @ %p.", name, target);
        return false;
    }
    uint8_t* tramp = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return false;
    memcpy(hk.original, target, len);
    memcpy(tramp, target, len);
    WriteAbsJump(tramp + len, reinterpret_cast<uintptr_t>(target + len), 14);
    FlushInstructionCache(GetCurrentProcess(), tramp, 64);
    DWORD old_prot = 0;
    if (!VirtualProtect(target, len, PAGE_EXECUTE_READWRITE, &old_prot)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }
    WriteAbsJump(target, reinterpret_cast<uintptr_t>(detour), len);
    VirtualProtect(target, len, old_prot, &old_prot);
    FlushInstructionCache(GetCurrentProcess(), target, len);
    hk.target = target; hk.trampoline = tramp; hk.patch_len = len; hk.installed = true;
    LogInfo("Hook installed: %s @ %p (%zuB)", name, target, len);
    return true;
}

void RestoreHookBytes(InlineHook& hk) {
    if (!hk.installed || !hk.target) return;
    DWORD old_prot = 0;
    if (VirtualProtect(hk.target, hk.patch_len, PAGE_EXECUTE_READWRITE, &old_prot)) {
        memcpy(hk.target, hk.original, hk.patch_len);
        VirtualProtect(hk.target, hk.patch_len, old_prot, &old_prot);
        FlushInstructionCache(GetCurrentProcess(), hk.target, hk.patch_len);
    }
}

void FreeHookTrampoline(InlineHook& hk) {
    if (hk.trampoline) { VirtualFree(hk.trampoline, 0, MEM_RELEASE); hk.trampoline = nullptr; }
    hk.target = nullptr; hk.installed = false;
}

bool TryOverrideIfGate(uint8_t* if_snd) {
    __try {
        uint8_t* meta_base = *reinterpret_cast<uint8_t**>(if_snd + 0x18);
        if (!meta_base) return false;
        uint16_t off = *reinterpret_cast<uint16_t*>(if_snd + 0xFC) & 0x1FFu;
        uint8_t* m = meta_base + off;
        uint32_t t_hash   = *reinterpret_cast<uint32_t*>(m + 0);
        uint32_t f_hash   = *reinterpret_cast<uint32_t*>(m + 4);
        uint32_t lhs_hash = *reinterpret_cast<uint32_t*>(m + 8);
        uint32_t rhs_hash = *reinterpret_cast<uint32_t*>(m + 17);

        uint32_t* branch_out = reinterpret_cast<uint32_t*>(if_snd + 0x11C); // 0=TRUE, 1=FALSE

        if (g_cfg.force_every_pop) {
            if (lhs_hash == kVarHeatWarmup && t_hash != kHashNullSound) {
                *branch_out = 0;
                return true;
            }
            if (lhs_hash == kVarPopRng &&
                (rhs_hash == kRhsMasterPop || rhs_hash == kRhsBranchFlame || rhs_hash == kRhsSubGate6F) &&
                t_hash != kHashNullSound) {
                *branch_out = 0;
                return true;
            }
        }

        if (g_cfg.ignore_min_rpm) {
            if (rhs_hash == kVarLiveRpm && t_hash != kHashNullSound) {
                *branch_out = 0;
                return true;
            }
            if (lhs_hash == kVarCurGear && t_hash == kHashNullSound && f_hash != kHashNullSound) {
                *branch_out = 1;
                return true;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall DetourIfEvalCond(uint8_t* if_snd) {
    InFlightGuard guard(&g_in_flight);
    g_orig_if_eval(if_snd);
    if (g_fire_ctx.active && if_snd) {
        if (TryOverrideIfGate(if_snd)) {
            ++g_fire_ctx.forced_count;
        }
    }
}

struct EligInfo {
    bool  has_bank = false;
    bool  attr_9d36 = false;
    bool  flag_837b30 = false;
    bool  cfg_flag = false;
    bool  fb_comp = false;
    float attr_val = 0.0f;

    uint32_t mask() const {
        return (attr_9d36 ? 1u : 0u) | (flag_837b30 ? 2u : 0u) |
               (cfg_flag ? 4u : 0u) | (fb_comp ? 8u : 0u);
    }
    bool eligible(const Config& cfg) const {
        if (!has_bank) return false;
        if (cfg.force_all_vehicles) return true;
        uint32_t m = mask();
        return (cfg.require_mask == 0) ? (m != 0) : ((m & cfg.require_mask) != 0);
    }
};

bool EvaluateEligibility(uint8_t* self, EligInfo& out, bool full_eval) {
    __try {
        uint8_t* owner = *reinterpret_cast<uint8_t**>(self + 0x10);
        if (!owner) return false;
        uint8_t* veh = *reinterpret_cast<uint8_t**>(owner + 0x40);
        uint8_t* cfg_wrap = *reinterpret_cast<uint8_t**>(owner + 0x48);
        if (!veh || !cfg_wrap) return false;
        uint8_t* cfg_data = *reinterpret_cast<uint8_t**>(cfg_wrap + 0x10);
        if (!cfg_data) return false;
        uint32_t bank = *reinterpret_cast<uint32_t*>(cfg_data + 0xA4);
        out.has_bank = (g_fn_has_bank(bank) != 0);
        if (!out.has_bank && !full_eval) return true;
        uint16_t attr_idx = *reinterpret_cast<uint16_t*>(veh + 0xA2);
        out.attr_val = g_fn_get_attr(attr_idx, kHashAttr9D36, 0.0f);
        out.attr_9d36 = (out.attr_val != 0.0f);
        if (!full_eval && g_cfg.require_mask == 1u) return true;
        out.flag_837b30 = (g_fn_flag_837b30(veh) != 0);
        uint32_t cfg_bits = *reinterpret_cast<uint32_t*>(cfg_data + 0x04);
        out.cfg_flag = ((cfg_bits & 0x0Cu) == 0x04u);
        alignas(16) uint8_t fb_ctx[0x80] = {};
        g_fn_fb_init(fb_ctx);
        uint8_t* veh_def = g_fn_get_veh_def(veh);
        if (veh_def) {
            uint32_t def_id = *reinterpret_cast<uint32_t*>(veh_def + 0x9C);
            if (g_fn_fb_lookup(def_id, fb_ctx) != 0) {
                void* comp = *reinterpret_cast<void**>(fb_ctx + 0x20);
                if (comp) out.fb_comp = (g_fn_fb_check(comp) != 0);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool FireNativeExhaustEvent(uint8_t* self, const Config& cfg, bool& spawned_out, uint32_t& forced_out) {
    spawned_out = false;
    forced_out = 0;
    __try {
        if (*reinterpret_cast<uint32_t*>(self + 0x1E8) == 1) return false;
        if (cfg.bypass_internal_cooldown) {
            *reinterpret_cast<uint32_t*>(self + 0x210) -= 128u;
        }
        uint32_t before_ts = *reinterpret_cast<uint32_t*>(self + 0x210);

        FireContext prev_ctx = g_fire_ctx;
        g_fire_ctx.active = true;
        g_fire_ctx.forced_count = 0;

        if (cfg.override_intensity) {
            alignas(16) uint8_t params[0x400];
            memset(params, 0, sizeof(params));
            g_fn_param_init(params);
            g_fn_param_set_f(params, kHashIntensity, cfg.intensity, 1);
            g_fn_dispatch(self, cfg.event_hash, params);
            g_fn_param_dtor(params + 0x37A);
        } else {
            g_fn_dispatch(self, cfg.event_hash, nullptr);
        }

        forced_out = g_fire_ctx.forced_count;
        g_fire_ctx = prev_ctx;

        spawned_out = (*reinterpret_cast<uint32_t*>(self + 0x210) != before_ts);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_fire_ctx.active = false;
        return false;
    }
}

uint32_t EffectiveCooldownMs(bool is_up) {
    uint32_t dir_cd = is_up ? g_cfg.upshift_cooldown_ms : g_cfg.downshift_cooldown_ms;
    return (dir_cd > g_cfg.min_cooldown_ms) ? dir_cd : g_cfg.min_cooldown_ms;
}

uint32_t EvaluateShiftChancePct(bool is_up, int8_t cur_gear, float rpm, float thr, const char*& skip_reason) {
    skip_reason = nullptr;
    if (is_up) {
        if (rpm < g_cfg.upshift_min_rpm) { skip_reason = "SKIP_RPM"; return 0u; }
        if (thr < g_cfg.upshift_min_throttle) { skip_reason = "SKIP_THR"; return 0u; }
        if (g_cfg.upshift_high_rpm <= g_cfg.upshift_min_rpm || rpm >= g_cfg.upshift_high_rpm) {
            return g_cfg.upshift_high_chance_pct;
        }
        return g_cfg.upshift_low_chance_pct;
    } else {
        if (static_cast<int32_t>(cur_gear) < g_cfg.downshift_min_gear) { skip_reason = "SKIP_GEAR"; return 0u; }
        if (rpm < g_cfg.downshift_min_rpm) { skip_reason = "SKIP_RPM"; return 0u; }
        if (g_cfg.downshift_high_rpm <= g_cfg.downshift_min_rpm || rpm >= g_cfg.downshift_high_rpm) {
            return g_cfg.downshift_high_chance_pct;
        }
        return g_cfg.downshift_low_chance_pct;
    }
}

struct ShiftAction {
    bool     ready = false;
    bool     scheduled = false;
    bool     is_up = false;
    bool     is_rapid = false;
    int8_t   prev_gear = 0;
    int8_t   cur_gear = 0;
    uint32_t delay_ms = 0;
    float    shift_rpm = 0.0f;
    float    shift_thr = 0.0f;
};

ShiftAction UpdateTrackState(uintptr_t key, int8_t cur_gear, float rpm, float thr, uint64_t now_ms) {
    ShiftAction act;
    AcquireSRWLockExclusive(&g_track_lock);
    TrackEntry* slot = nullptr;
    TrackEntry* oldest = &g_track[0];
    for (size_t i = 0; i < kMaxTrackEntries; ++i) {
        if (g_track[i].key == key || g_track[i].key == 0) { slot = &g_track[i]; break; }
        if (g_track[i].last_seen_ms < oldest->last_seen_ms) oldest = &g_track[i];
    }
    if (!slot) slot = oldest;
    if (slot->key != key) {
        *slot = {};
        slot->key = key;
        slot->last_gear = cur_gear;
        slot->last_seen_ms = now_ms;
        ReleaseSRWLockExclusive(&g_track_lock);
        return act;
    }

    int8_t prev = slot->last_gear;
    slot->last_gear = cur_gear;
    slot->last_seen_ms = now_ms;

    // 1. Detect a genuine gear change on this frame
    if (cur_gear > 0 && prev > 0 && cur_gear != prev) {
        bool is_up = (cur_gear > prev);
        bool dir_enabled = (is_up && g_cfg.upshift) || (!is_up && g_cfg.downshift);
        if (dir_enabled) {
            int delta = static_cast<int>(cur_gear) - static_cast<int>(prev);
            if (delta < 0) delta = -delta;
            bool is_rapid = (delta >= 2) ||
                            (slot->last_shift_ms != 0 && (now_ms - slot->last_shift_ms) < g_cfg.rapid_shift_window_ms);
            slot->last_shift_ms = now_ms;

            uint32_t delay_ms = is_up ? g_cfg.upshift_delay_ms : g_cfg.downshift_delay_ms;
            if (is_rapid && g_cfg.multi_shift_delay_ms > delay_ms) {
                delay_ms = g_cfg.multi_shift_delay_ms;
            }

            if (delay_ms > 0) {
                if (!slot->pending || g_cfg.reschedule_on_rapid) {
                    slot->pending = true;
                    slot->pending_is_up = is_up;
                    slot->pending_is_rapid = is_rapid;
                    slot->pending_prev_gear = prev;
                    slot->pending_cur_gear = cur_gear;
                    slot->pending_delay_ms = delay_ms;
                    slot->pending_rpm = rpm;
                    slot->pending_thr = thr;
                    slot->pending_fire_at_ms = now_ms + delay_ms;
                    act.scheduled = true;
                    act.is_up = is_up;
                    act.is_rapid = is_rapid;
                    act.prev_gear = prev;
                    act.cur_gear = cur_gear;
                    act.delay_ms = delay_ms;
                    act.shift_rpm = rpm;
                    act.shift_thr = thr;
                }
            } else {
                slot->pending = false;
                act.ready = true;
                act.is_up = is_up;
                act.is_rapid = is_rapid;
                act.prev_gear = prev;
                act.cur_gear = cur_gear;
                act.delay_ms = 0;
                act.shift_rpm = rpm;
                act.shift_thr = thr;
            }
        }
    }

    // 2. Check if a previously scheduled delayed shift is due
    if (!act.ready && slot->pending && now_ms >= slot->pending_fire_at_ms) {
        act.ready = true;
        act.is_up = slot->pending_is_up;
        act.is_rapid = slot->pending_is_rapid;
        act.prev_gear = slot->pending_prev_gear;
        act.cur_gear = slot->pending_cur_gear;
        act.delay_ms = slot->pending_delay_ms;
        act.shift_rpm = slot->pending_rpm;
        act.shift_thr = slot->pending_thr;
        slot->pending = false;
    }

    ReleaseSRWLockExclusive(&g_track_lock);
    return act;
}

bool IsOnCooldown(uintptr_t key, uint64_t now_ms, uint32_t cooldown_ms) {
    bool blocked = false;
    AcquireSRWLockShared(&g_track_lock);
    for (size_t i = 0; i < kMaxTrackEntries; ++i) {
        if (g_track[i].key == key) {
            blocked = (now_ms - g_track[i].last_fire_ms) < cooldown_ms;
            break;
        }
    }
    ReleaseSRWLockShared(&g_track_lock);
    return blocked;
}

void CommitLastFire(uintptr_t key, uint64_t now_ms) {
    AcquireSRWLockExclusive(&g_track_lock);
    for (size_t i = 0; i < kMaxTrackEntries; ++i) {
        if (g_track[i].key == key) {
            g_track[i].last_fire_ms = now_ms;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_track_lock);
}

bool ReadShiftTelemetry(uint8_t* self, uint32_t& disabled, int8_t& cur_gear, float& rpm, float& throttle) {
    __try {
        disabled = *reinterpret_cast<uint32_t*>(self + 0x1E8);
        cur_gear = *reinterpret_cast<int8_t*>(self + 0x260);
        rpm      = *reinterpret_cast<float*>(self + 0x240);
        throttle = *reinterpret_cast<float*>(self + 0x21C);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void __fastcall DetourUpdateShifts(uint8_t* self) {
    InFlightGuard guard(&g_in_flight);
    if (!self) return;
    g_orig_update(self);
    if (!g_cfg.enabled) return;

    uint32_t disabled = 1;
    int8_t cur_gear = 0;
    float rpm = 0.0f, throttle = 0.0f;
    if (!ReadShiftTelemetry(self, disabled, cur_gear, rpm, throttle) || disabled == 1) return;

    uintptr_t key = reinterpret_cast<uintptr_t>(self);
    uint64_t now_ms = GetTickCount64();
    ShiftAction act = UpdateTrackState(key, cur_gear, rpm, throttle, now_ms);

    if (!act.ready) {
        if (act.scheduled && g_cfg.log_shifts) {
            EligInfo info;
            if (EvaluateEligibility(self, info, false) && info.eligible(g_cfg)) {
                LogDebug("%s %d->%d | SCHED delay=%ums rapid=%d | rpm=%.2f thr=%.2f",
                         act.is_up ? "UPSHIFT" : "DOWNSHIFT",
                         static_cast<int>(act.prev_gear), static_cast<int>(act.cur_gear),
                         act.delay_ms, act.is_rapid ? 1 : 0, act.shift_rpm, act.shift_thr);
            }
        }
        return;
    }

    EligInfo info;
    if (!EvaluateEligibility(self, info, g_cfg.log_shifts)) return;
    if (!info.eligible(g_cfg)) return;

    // 1. Check gear, RPM & throttle thresholds (does not consume cooldown)
    const char* skip_reason = nullptr;
    uint32_t chance_pct = EvaluateShiftChancePct(act.is_up, act.cur_gear, act.shift_rpm, act.shift_thr, skip_reason);
    if (chance_pct == 0u) {
        if (g_cfg.log_shifts) {
            LogDebug("%s %d->%d | %s | rpm=%.2f thr=%.2f | mask=%u",
                     act.is_up ? "UPSHIFT" : "DOWNSHIFT",
                     static_cast<int>(act.prev_gear), static_cast<int>(act.cur_gear),
                     skip_reason ? skip_reason : "SKIP_CFG",
                     act.shift_rpm, act.shift_thr, info.mask());
        }
        return;
    }

    // 2. Check directional cooldown before rolling RNG
    uint32_t cooldown_ms = EffectiveCooldownMs(act.is_up);
    if (IsOnCooldown(key, now_ms, cooldown_ms)) {
        if (g_cfg.log_shifts) {
            LogDebug("%s %d->%d | SKIP_CD rapid=%d | rpm=%.2f thr=%.2f | mask=%u",
                     act.is_up ? "UPSHIFT" : "DOWNSHIFT",
                     static_cast<int>(act.prev_gear), static_cast<int>(act.cur_gear),
                     act.is_rapid ? 1 : 0, act.shift_rpm, act.shift_thr, info.mask());
        }
        return;
    }

    // 3. Roll probability (missed roll does not consume cooldown)
    if (chance_pct < 100u && NextRoll100() >= chance_pct) {
        if (g_cfg.log_shifts) {
            LogDebug("%s %d->%d | SKIP_RNG ch=%u%% | rpm=%.2f thr=%.2f | mask=%u",
                     act.is_up ? "UPSHIFT" : "DOWNSHIFT",
                     static_cast<int>(act.prev_gear), static_cast<int>(act.cur_gear),
                     chance_pct, act.shift_rpm, act.shift_thr, info.mask());
        }
        return;
    }

    // 4. Commit cooldown and trigger native pop+flame
    CommitLastFire(key, now_ms);
    bool spawned = false;
    uint32_t forced = 0;
    FireNativeExhaustEvent(self, g_cfg, spawned, forced);

    if (g_cfg.log_shifts) {
        LogDebug("%s %d->%d | FIRE ch=%u%% dly=%ums rapid=%d | rpm=%.2f thr=%.2f | mask=%u | sp=%d gf=%u",
                 act.is_up ? "UPSHIFT" : "DOWNSHIFT",
                 static_cast<int>(act.prev_gear), static_cast<int>(act.cur_gear),
                 chance_pct, act.delay_ms, act.is_rapid ? 1 : 0,
                 act.shift_rpm, act.shift_thr, info.mask(),
                 spawned ? 1 : 0, forced);
    }
}

bool TryInstallHooks() {
    if (InterlockedCompareExchange(&g_installed, 0, 0) != 0) return true;
    uintptr_t base = getGameBase();
    if (!base) return false;
    if (memcmp(reinterpret_cast<uint8_t*>(base + kRvaCheckFlag837B30), kExpectedFlag837B30, 4) != 0 ||
        memcmp(reinterpret_cast<uint8_t*>(base + kRvaDispatchEvent), kExpectedDispatchEvent, kPatchLen17) != 0) {
        LogInfo("ERROR: build mismatch.");
        return false;
    }
    g_fn_dispatch    = reinterpret_cast<FnDispatchEvent>(base + kRvaDispatchEvent);
    g_fn_flag_837b30 = reinterpret_cast<FnCheckFlag837B30>(base + kRvaCheckFlag837B30);
    g_fn_get_attr    = reinterpret_cast<FnGetVehFloatAttr>(base + kRvaGetVehFloatAttr);
    g_fn_has_bank    = reinterpret_cast<FnHasEffectBank>(base + kRvaHasEffectBank);
    g_fn_param_init  = reinterpret_cast<FnParamInit>(base + kRvaParamInit);
    g_fn_param_set_f = reinterpret_cast<FnParamSetFloat>(base + kRvaParamSetFloat);
    g_fn_param_dtor  = reinterpret_cast<FnParamDtor>(base + kRvaParamDtor);
    g_fn_fb_init     = reinterpret_cast<FnFbCtxInit>(base + kRvaFbCtxInit);
    g_fn_get_veh_def = reinterpret_cast<FnGetVehDef>(base + kRvaGetVehDef);
    g_fn_fb_lookup   = reinterpret_cast<FnFbLookup>(base + kRvaFbLookup);
    g_fn_fb_check    = reinterpret_cast<FnFbCheck>(base + kRvaFbCheck);

    if (!InstallHook(g_hook_if_eval, reinterpret_cast<uint8_t*>(base + kRvaIfEvalCond),
                     kExpectedIfEvalCond, kPatchLen18, reinterpret_cast<void*>(&DetourIfEvalCond), "IfEvalCond"))
        return false;
    g_orig_if_eval = reinterpret_cast<FnIfEvalCond>(g_hook_if_eval.trampoline);

    if (!InstallHook(g_hook_update, reinterpret_cast<uint8_t*>(base + kRvaUpdateShifts),
                     kExpectedUpdateShifts, kPatchLen17, reinterpret_cast<void*>(&DetourUpdateShifts), "UpdateExhaustAndShifts")) {
        RestoreHookBytes(g_hook_if_eval); FreeHookTrampoline(g_hook_if_eval);
        return false;
    }
    g_orig_update = reinterpret_cast<FnUpdateShifts>(g_hook_update.trampoline);

    InterlockedExchange(&g_installed, 1);
    LogInfo("v%s ready (mode=%s evt=0x%08X up=%.2f/%.2f %u/%u%% dn=%.2f/%.2f g>=%d %u/%u%% dly=%u/%ums cd=%u/%ums)",
            kPluginVersion, g_cfg.mode, g_cfg.event_hash,
            g_cfg.upshift_min_rpm, g_cfg.upshift_high_rpm, g_cfg.upshift_low_chance_pct, g_cfg.upshift_high_chance_pct,
            g_cfg.downshift_min_rpm, g_cfg.downshift_high_rpm, g_cfg.downshift_min_gear,
            g_cfg.downshift_low_chance_pct, g_cfg.downshift_high_chance_pct,
            g_cfg.downshift_delay_ms, g_cfg.multi_shift_delay_ms,
            g_cfg.upshift_cooldown_ms, g_cfg.downshift_cooldown_ms);
    return true;
}

void UninstallAll() {
    if (InterlockedExchange(&g_installed, 0) != 0) {
        RestoreHookBytes(g_hook_update);
        RestoreHookBytes(g_hook_if_eval);
        for (int i = 0; i < 200 && InterlockedCompareExchange(&g_in_flight, 0, 0) > 0; ++i) Sleep(1);
        FreeHookTrampoline(g_hook_update);
        FreeHookTrampoline(g_hook_if_eval);
    }
}

void OnUnload() { UninstallAll(); }

void EnsureInit() {
    static volatile LONG s_cfg_loaded = 0;
    if (InterlockedCompareExchange(&s_cfg_loaded, 1, 0) == 0) {
        BuildPaths();
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (GetFileAttributesExW(g_ini_path, GetFileExInfoStandard, &fad)) g_ini_mtime = fad.ftLastWriteTime;
        g_last_ini_check_ms = GetTickCount64();
        LoadConfig();
    }
}

void ScriptMain() {
    EnsureInit();
    for (;;) {
        if (InterlockedCompareExchange(&g_installed, 0, 0) == 0) TryInstallHooks();
        MaybeReloadConfig();
        scriptWait(250);
    }
}

} // namespace

extern "C" __declspec(dllexport) void ViceHookOnLoad() {
    EnsureInit();
    TryInstallHooks();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = hModule;
        DisableThreadLibraryCalls(hModule);
        if (!g_log_cs_init) { InitializeCriticalSection(&g_log_cs); g_log_cs_init = true; }
        unloadHandlerRegister(hModule, OnUnload);
        scriptRegister(hModule, ScriptMain);
    } else if (reason == DLL_PROCESS_DETACH) {
        UninstallAll();
        if (g_log_cs_init) { DeleteCriticalSection(&g_log_cs); g_log_cs_init = false; }
    }
    return TRUE;
}
