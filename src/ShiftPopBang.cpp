#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstdarg>

// ViceHook bridge imports (resolved at runtime by VISE's preloaded ViceHook.dll)
extern "C" {
    uintptr_t getGameBase();
    void logLine(const char* text);
    void unloadHandlerRegister(HMODULE module, void (*handler)());
    void scriptRegister(HMODULE module, void (*entry)());
    void scriptWait(DWORD ms);
}

namespace {

constexpr const char* kPluginVersion = "1.0.0";

// JOAAT32 event & parameter hashes (game_scarlett_master.exe 1.0.2.1)
constexpr uint32_t kHashOverrun    = 0xD09AE492u; // native exhaust pop/flame (overrun) event
constexpr uint32_t kHashUpshift    = 0xF57E41C7u; // "UPSHIFT"
constexpr uint32_t kHashDownshift  = 0x5BBB19E3u; // "DOWNSHIFT"
constexpr uint32_t kHashIntensity  = 0xEFCD993Du; // "intensity"
constexpr uint32_t kHashAttr9D36   = 0x9D36F59Du; // compatible exhaust mod vehicle attribute
constexpr uint32_t kHashParamRpm   = 0x21D13057u; // vehicle audio RPM parameter (+0x244)
constexpr uint32_t kHashParamRpm2  = 0x5B924509u; // live vehicle audio RPM parameter (+0x240)
constexpr uint32_t kHashParamThr   = 0x918028C4u; // vehicle audio throttle parameter (+0x21C)

// RVAs verified on Xbox Series build 1.0.2.1 (COFF timestamp 0x6AF783D4)
constexpr uintptr_t kRvaUpdateShifts    = 0x00837590u;
constexpr uintptr_t kRvaDispatchEvent   = 0x008407B0u;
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

constexpr size_t kPatchLen = 17;

// Exact RIP-independent prologues verified before patching
constexpr uint8_t kExpectedUpdateShifts[kPatchLen] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x81, 0xEC, 0x30, 0x04, 0x00, 0x00
};

constexpr uint8_t kExpectedDispatchEvent[kPatchLen] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x81, 0xEC, 0xF0, 0x03, 0x00, 0x00
};

constexpr uint8_t kExpectedFlag837B30[4] = { 0x48, 0x83, 0xEC, 0x28 };

using FnUpdateShifts    = void(__fastcall*)(uint8_t* self);
using FnDispatchEvent   = void(__fastcall*)(uint8_t* self, uint32_t event_hash, void* params);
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
    bool     enabled = true;
    bool     upshift = true;
    bool     downshift = true;
    uint32_t event_hash = kHashOverrun;
    float    intensity = 1.0f;
    bool     override_intensity = true;
    float    fake_event_rpm = 0.95f;
    float    fake_event_throttle = 0.0f;
    uint32_t min_cooldown_ms = 35;
    bool     bypass_internal_cooldown = true;
    uint32_t require_mask = 1;
    bool     force_all_vehicles = false;
    bool     suppress_vanilla_shift = true;
    bool     log_shifts = false;
    bool     log_vanilla_events = false;
};

struct InlineHook {
    uint8_t* target = nullptr;
    uint8_t* trampoline = nullptr;
    uint8_t  original[kPatchLen] = {};
    bool     installed = false;
};

struct TrackEntry {
    uintptr_t key = 0;
    int8_t    last_gear = 0;
    uint64_t  last_fire_ms = 0;
    uint64_t  last_seen_ms = 0;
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

InlineHook            g_hook_update;
InlineHook            g_hook_dispatch;
volatile LONG         g_installed = 0;
volatile LONG         g_in_flight = 0;

thread_local uint8_t* g_in_update_self = nullptr;

FnUpdateShifts        g_orig_update = nullptr;
FnDispatchEvent       g_fn_dispatch = nullptr;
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

#define LogInfo(...) WriteLogEx(true, (g_cfg.log_shifts || g_cfg.log_vanilla_events), __VA_ARGS__)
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

void LoadConfig() {
    g_cfg.enabled                  = GetPrivateProfileIntW(L"ShiftPopBang", L"Enabled", 1, g_ini_path) != 0;
    g_cfg.upshift                  = GetPrivateProfileIntW(L"ShiftPopBang", L"Upshift", 1, g_ini_path) != 0;
    g_cfg.downshift                = GetPrivateProfileIntW(L"ShiftPopBang", L"Downshift", 1, g_ini_path) != 0;
    g_cfg.event_hash               = ReadIniU32(L"EventHash", kHashOverrun);
    g_cfg.intensity                = ReadIniFloat(L"Intensity", 1.0f);
    g_cfg.override_intensity       = GetPrivateProfileIntW(L"ShiftPopBang", L"OverrideIntensity", 1, g_ini_path) != 0;
    g_cfg.fake_event_rpm           = ReadIniFloat(L"FakeEventRpm", 0.95f);
    g_cfg.fake_event_throttle      = ReadIniFloat(L"FakeEventThrottle", 0.0f);
    g_cfg.min_cooldown_ms          = static_cast<uint32_t>(GetPrivateProfileIntW(L"ShiftPopBang", L"MinCooldownMs", 35, g_ini_path));
    g_cfg.bypass_internal_cooldown = GetPrivateProfileIntW(L"ShiftPopBang", L"BypassInternalCooldown", 1, g_ini_path) != 0;
    g_cfg.require_mask             = ReadIniU32(L"RequireMask", 1);
    g_cfg.force_all_vehicles       = GetPrivateProfileIntW(L"ShiftPopBang", L"ForceAllVehicles", 0, g_ini_path) != 0;
    g_cfg.suppress_vanilla_shift   = GetPrivateProfileIntW(L"ShiftPopBang", L"SuppressVanillaShiftEvents", 1, g_ini_path) != 0;
    g_cfg.log_shifts               = GetPrivateProfileIntW(L"ShiftPopBang", L"LogShifts", 0, g_ini_path) != 0;
    g_cfg.log_vanilla_events       = GetPrivateProfileIntW(L"ShiftPopBang", L"LogVanillaEvents", 0, g_ini_path) != 0;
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
    LogInfo("INI reloaded: enabled=%d up=%d down=%d evt=0x%08X int=%.2f fakeRpm=%.2f fakeThr=%.2f cd=%ums reqMask=%u supVan=%d",
            g_cfg.enabled ? 1 : 0, g_cfg.upshift ? 1 : 0, g_cfg.downshift ? 1 : 0,
            g_cfg.event_hash, g_cfg.intensity, g_cfg.fake_event_rpm, g_cfg.fake_event_throttle,
            g_cfg.min_cooldown_ms, g_cfg.require_mask, g_cfg.suppress_vanilla_shift ? 1 : 0);
}

void WriteAbsJump(uint8_t* dst, uintptr_t addr, size_t total_len) {
    dst[0] = 0xFF;
    dst[1] = 0x25;
    *reinterpret_cast<uint32_t*>(dst + 2) = 0;
    *reinterpret_cast<uint64_t*>(dst + 6) = static_cast<uint64_t>(addr);
    for (size_t i = 14; i < total_len; ++i) {
        dst[i] = 0x90;
    }
}

bool InstallHook(InlineHook& hk, uint8_t* target, const uint8_t* expected, void* detour, const char* name) {
    if (hk.installed) return true;
    if (memcmp(target, expected, kPatchLen) != 0) {
        LogInfo("ERROR: prologue mismatch for %s @ %p (build incompatible, not patched).", name, target);
        return false;
    }

    uint8_t* tramp = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) {
        LogInfo("ERROR: VirtualAlloc failed for %s.", name);
        return false;
    }

    memcpy(hk.original, target, kPatchLen);
    memcpy(tramp, target, kPatchLen);
    WriteAbsJump(tramp + kPatchLen, reinterpret_cast<uintptr_t>(target + kPatchLen), 14);
    FlushInstructionCache(GetCurrentProcess(), tramp, 64);

    DWORD old_prot = 0;
    if (!VirtualProtect(target, kPatchLen, PAGE_EXECUTE_READWRITE, &old_prot)) {
        LogInfo("ERROR: VirtualProtect failed for %s.", name);
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }

    WriteAbsJump(target, reinterpret_cast<uintptr_t>(detour), kPatchLen);
    VirtualProtect(target, kPatchLen, old_prot, &old_prot);
    FlushInstructionCache(GetCurrentProcess(), target, kPatchLen);

    hk.target = target;
    hk.trampoline = tramp;
    hk.installed = true;
    LogInfo("Hook installed: %s @ %p", name, target);
    return true;
}

void RestoreHookBytes(InlineHook& hk) {
    if (!hk.installed || !hk.target) return;
    DWORD old_prot = 0;
    if (VirtualProtect(hk.target, kPatchLen, PAGE_EXECUTE_READWRITE, &old_prot)) {
        memcpy(hk.target, hk.original, kPatchLen);
        VirtualProtect(hk.target, kPatchLen, old_prot, &old_prot);
        FlushInstructionCache(GetCurrentProcess(), hk.target, kPatchLen);
    }
}

void FreeHookTrampoline(InlineHook& hk) {
    if (hk.trampoline) {
        VirtualFree(hk.trampoline, 0, MEM_RELEASE);
        hk.trampoline = nullptr;
    }
    hk.target = nullptr;
    hk.installed = false;
}

struct EligInfo {
    bool  has_bank = false;
    bool  attr_9d36 = false;
    bool  flag_837b30 = false;
    bool  cfg_flag = false;
    bool  fb_comp = false;
    float attr_val = 0.0f;

    uint32_t mask() const {
        return (attr_9d36 ? 1u : 0u) |
               (flag_837b30 ? 2u : 0u) |
               (cfg_flag ? 4u : 0u) |
               (fb_comp ? 8u : 0u);
    }

    bool eligible(const Config& cfg) const {
        if (!has_bank) return false;
        if (cfg.force_all_vehicles) return true;
        uint32_t m = mask();
        return (cfg.require_mask == 0) ? (m != 0) : ((m & cfg.require_mask) != 0);
    }
};

// Fast path: when full_eval is false and require_mask == 1, skip unused native checks.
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

        if (!full_eval && g_cfg.require_mask == 1u) {
            return true;
        }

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
                if (comp) {
                    out.fb_comp = (g_fn_fb_check(comp) != 0);
                }
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool FireNativeExhaustEvent(uint8_t* self, const Config& cfg, bool& spawned_out) {
    spawned_out = false;
    __try {
        if (*reinterpret_cast<uint32_t*>(self + 0x1E8) == 1) return false;

        if (cfg.bypass_internal_cooldown) {
            // Rewind internal last_event_time_ms (61 ms cooldown check at +0x8407E0)
            *reinterpret_cast<uint32_t*>(self + 0x210) -= 128u;
        }

        uint32_t before_ts = *reinterpret_cast<uint32_t*>(self + 0x210);

        if (cfg.override_intensity || cfg.fake_event_rpm > 0.0f || cfg.fake_event_throttle > 0.0f) {
            alignas(16) uint8_t params[0x400];
            memset(params, 0, sizeof(params));
            g_fn_param_init(params);
            if (cfg.override_intensity) {
                g_fn_param_set_f(params, kHashIntensity, cfg.intensity, 1);
            }
            if (cfg.fake_event_rpm > 0.0f) {
                g_fn_param_set_f(params, kHashParamRpm, cfg.fake_event_rpm, 1);
                g_fn_param_set_f(params, kHashParamRpm2, cfg.fake_event_rpm, 1);
            }
            if (cfg.fake_event_throttle > 0.0f) {
                g_fn_param_set_f(params, kHashParamThr, cfg.fake_event_throttle, 1);
            }
            g_fn_dispatch(self, cfg.event_hash, params);
            g_fn_param_dtor(params + 0x37A);
        } else {
            g_fn_dispatch(self, cfg.event_hash, nullptr);
        }

        // +0x840A21 only updates +0x210 when +0x4A72C0 returned a valid spawned handle
        spawned_out = (*reinterpret_cast<uint32_t*>(self + 0x210) != before_ts);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool RecordShiftAndCheckCooldown(uintptr_t key, int8_t cur_gear, uint64_t now_ms,
                                 bool& is_shift, int8_t& prev_gear_out, bool& can_fire) {
    is_shift = false;
    can_fire = false;
    prev_gear_out = 0;

    AcquireSRWLockExclusive(&g_track_lock);
    TrackEntry* slot = nullptr;
    TrackEntry* oldest = &g_track[0];

    for (size_t i = 0; i < kMaxTrackEntries; ++i) {
        if (g_track[i].key == key || g_track[i].key == 0) {
            slot = &g_track[i];
            break;
        }
        if (g_track[i].last_seen_ms < oldest->last_seen_ms) {
            oldest = &g_track[i];
        }
    }
    if (!slot) slot = oldest;

    if (slot->key != key) {
        slot->key = key;
        slot->last_gear = cur_gear;
        slot->last_fire_ms = 0;
        slot->last_seen_ms = now_ms;
        ReleaseSRWLockExclusive(&g_track_lock);
        return false;
    }

    int8_t prev = slot->last_gear;
    slot->last_gear = cur_gear;
    slot->last_seen_ms = now_ms;

    if (cur_gear > 0 && prev > 0 && cur_gear != prev) {
        is_shift = true;
        prev_gear_out = prev;
        if (now_ms - slot->last_fire_ms >= g_cfg.min_cooldown_ms) {
            can_fire = true;
            slot->last_fire_ms = now_ms;
        }
    }

    ReleaseSRWLockExclusive(&g_track_lock);
    return is_shift;
}

bool ReadShiftTelemetry(uint8_t* self, uint32_t& disabled, int8_t& cur_gear, float& rpm, float& throttle) {
    __try {
        disabled = *reinterpret_cast<uint32_t*>(self + 0x1E8);
        cur_gear = *reinterpret_cast<int8_t*>(self + 0x260);
        rpm      = *reinterpret_cast<float*>(self + 0x240);
        throttle = *reinterpret_cast<float*>(self + 0x21C);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall DetourDispatchEvent(uint8_t* self, uint32_t event_hash, void* params) {
    InFlightGuard guard(&g_in_flight);
    if (!self) return;

    if (g_cfg.enabled && (g_cfg.suppress_vanilla_shift || g_cfg.log_vanilla_events)) {
        bool is_shift_evt = (event_hash == kHashUpshift || event_hash == kHashDownshift);
        bool maybe_suppress = g_cfg.suppress_vanilla_shift && is_shift_evt && (g_in_update_self == self);

        // Fast-path: skip eligibility lookup entirely for non-shift events when logging is off.
        if (maybe_suppress || g_cfg.log_vanilla_events) {
            EligInfo info;
            if (EvaluateEligibility(self, info, g_cfg.log_vanilla_events) && info.eligible(g_cfg)) {
                if (maybe_suppress) {
                    if (g_cfg.log_vanilla_events) {
                        LogDebug("VANILLA SUPPRESSED evt=0x%08X params=%p mask=%u",
                                 event_hash, params, info.mask());
                    }
                    return;
                }
                if (g_cfg.log_vanilla_events) {
                    LogDebug("VANILLA PASS evt=0x%08X params=%p mask=%u",
                             event_hash, params, info.mask());
                }
            }
        }
    }

    g_fn_dispatch(self, event_hash, params);
}

void __fastcall DetourUpdateShifts(uint8_t* self) {
    InFlightGuard guard(&g_in_flight);
    if (!self) return;

    uint8_t* prev_tls = g_in_update_self;
    g_in_update_self = self;
    g_orig_update(self);
    g_in_update_self = prev_tls;

    if (!g_cfg.enabled) return;

    uint32_t disabled = 1;
    int8_t cur_gear = 0;
    float rpm = 0.0f;
    float throttle = 0.0f;
    if (!ReadShiftTelemetry(self, disabled, cur_gear, rpm, throttle) || disabled == 1) {
        return;
    }

    bool is_shift = false;
    bool can_fire = false;
    int8_t prev_gear = 0;
    if (!RecordShiftAndCheckCooldown(reinterpret_cast<uintptr_t>(self), cur_gear, GetTickCount64(),
                                     is_shift, prev_gear, can_fire)) {
        return;
    }

    bool is_up = (cur_gear > prev_gear);
    bool is_down = (cur_gear < prev_gear);
    if ((is_up && !g_cfg.upshift) || (is_down && !g_cfg.downshift)) {
        return;
    }

    EligInfo info;
    if (!EvaluateEligibility(self, info, g_cfg.log_shifts)) return;

    bool will_fire = can_fire && info.eligible(g_cfg);
    bool spawned = false;

    if (will_fire) {
        FireNativeExhaustEvent(self, g_cfg, spawned);
    }

    if (g_cfg.log_shifts) {
        LogDebug("%s %d->%d | rpm=%.2f thr=%.2f | bank=%d attr=%.2f flag=%d cfg=%d fb=%d (mask=%u) | fire=%d spawned=%d evt=0x%08X",
                 is_up ? "UPSHIFT" : "DOWNSHIFT",
                 static_cast<int>(prev_gear), static_cast<int>(cur_gear),
                 rpm, throttle,
                 info.has_bank ? 1 : 0, info.attr_val,
                 info.flag_837b30 ? 1 : 0, info.cfg_flag ? 1 : 0, info.fb_comp ? 1 : 0,
                 info.mask(), will_fire ? 1 : 0, spawned ? 1 : 0, g_cfg.event_hash);
    }
}

bool TryInstallHooks() {
    if (InterlockedCompareExchange(&g_installed, 0, 0) != 0) return true;

    uintptr_t base = getGameBase();
    if (!base) return false;

    uint8_t* p_flag = reinterpret_cast<uint8_t*>(base + kRvaCheckFlag837B30);
    if (memcmp(p_flag, kExpectedFlag837B30, sizeof(kExpectedFlag837B30)) != 0) {
        LogInfo("ERROR: prologue mismatch for 0x837B30 @ %p (incompatible build?).", p_flag);
        return false;
    }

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

    uint8_t* p_disp = reinterpret_cast<uint8_t*>(base + kRvaDispatchEvent);
    if (!InstallHook(g_hook_dispatch, p_disp, kExpectedDispatchEvent,
                     reinterpret_cast<void*>(&DetourDispatchEvent),
                     "DispatchExhaustEvent")) {
        return false;
    }
    g_fn_dispatch = reinterpret_cast<FnDispatchEvent>(g_hook_dispatch.trampoline);

    if (!InstallHook(g_hook_update, reinterpret_cast<uint8_t*>(base + kRvaUpdateShifts),
                     kExpectedUpdateShifts, reinterpret_cast<void*>(&DetourUpdateShifts),
                     "UpdateExhaustAndShifts")) {
        RestoreHookBytes(g_hook_dispatch);
        FreeHookTrampoline(g_hook_dispatch);
        return false;
    }
    g_orig_update = reinterpret_cast<FnUpdateShifts>(g_hook_update.trampoline);

    InterlockedExchange(&g_installed, 1);
    LogInfo("v%s ready (base=0x%llX, evt=0x%08X, up=%d, down=%d, int=%.2f, fakeRpm=%.2f, reqMask=%u, cd=%ums)",
            kPluginVersion, static_cast<unsigned long long>(base),
            g_cfg.event_hash, g_cfg.upshift ? 1 : 0, g_cfg.downshift ? 1 : 0,
            g_cfg.intensity, g_cfg.fake_event_rpm, g_cfg.require_mask, g_cfg.min_cooldown_ms);
    return true;
}

void UninstallAll() {
    if (InterlockedExchange(&g_installed, 0) != 0) {
        RestoreHookBytes(g_hook_update);
        RestoreHookBytes(g_hook_dispatch);

        // Wait briefly for any in-flight detour calls to exit before freeing trampolines
        for (int i = 0; i < 200 && InterlockedCompareExchange(&g_in_flight, 0, 0) > 0; ++i) {
            Sleep(1);
        }

        FreeHookTrampoline(g_hook_update);
        FreeHookTrampoline(g_hook_dispatch);
        LogInfo("Hooks removed cleanly.");
    }
}

void OnUnload() {
    UninstallAll();
}

void EnsureInit() {
    static volatile LONG s_cfg_loaded = 0;
    if (InterlockedCompareExchange(&s_cfg_loaded, 1, 0) == 0) {
        BuildPaths();
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (GetFileAttributesExW(g_ini_path, GetFileExInfoStandard, &fad)) {
            g_ini_mtime = fad.ftLastWriteTime;
        }
        g_last_ini_check_ms = GetTickCount64();
        LoadConfig();
    }
}

void ScriptMain() {
    EnsureInit();
    for (;;) {
        if (InterlockedCompareExchange(&g_installed, 0, 0) == 0) {
            TryInstallHooks();
        }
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
        if (!g_log_cs_init) {
            InitializeCriticalSection(&g_log_cs);
            g_log_cs_init = true;
        }
        unloadHandlerRegister(hModule, OnUnload);
        scriptRegister(hModule, ScriptMain);
    } else if (reason == DLL_PROCESS_DETACH) {
        UninstallAll();
        if (g_log_cs_init) {
            DeleteCriticalSection(&g_log_cs);
            g_log_cs_init = false;
        }
    }
    return TRUE;
}
