// RoofLightSync.asi by Kainey - roof light bar follows the high beams, VISE (GTA VI 1.0.2.1), separate from the main mod.
// Copyright (c) 2026 Kainey - MIT License (see LICENSE): free to modify and share, keep the credit.
// CREDITS: created by Kainey, written with full assistance from Claude (Anthropic).
//   - Light bar (groups 3 and 4 of the game's list): follows the high beams, manual or automatic.
//
// NOTES - light groups (found by testing in game, not from official documentation):
//   - The roof light bar answers to groups 3 and 4 of the game's own list of light groups (counting
//     from 0). It was confirmed working with both switched together; which of the two is the bar
//     was not isolated. Their hashes are read from the game at run time.
//   - High beams: group hash 0xE3A0BAC9 (read only, never changed by this mod).
//   - "Unknown 4" (0x9A7EC23C) lit the fog lamps in testing, but following the high beams did not
//     work reliably either.
//   - WARNING: switching "unknown 4" on with the automatic headlights can cause a loop (suspected,
//     seen in a dark forest): the extra light makes the game drop back to low beams, the lamps go
//     off, the high beams return, and everything blinks at regular intervals.
//     This is why "unknown 4" was not included in this mod.
//   - Tested on game build 1.0.2.1 only; other vehicles may use these groups differently.
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "vise.h"

namespace {

const vise_host_api_v1* g_host = nullptr;
vise_handle_t g_script{};
std::atomic<bool> g_running{true};
bool g_broken = false;

struct Handle {
    uint64_t lo = 0, hi = 0;
    bool valid() const { return lo || hi; }
    bool operator==(const Handle& o) const { return lo == o.lo && hi == o.hi; }
};
struct Native { const char* name; uint64_t hash; };

Native N_PLAYER_PED {"PLAYER::PLAYER_PED_ID",         0x6471F11FF69D8A77ull};
Native N_VEH_USING  {"PED::GET_VEHICLE_PED_IS_USING", 0xE5D157829F6B52FEull};
Native N_GET_LIGHT  {"VEHICLE::_GET_LIGHTS_STATE",    0x67AB7A0838693A63ull};
Native N_SET_LIGHT  {"VEHICLE::_SET_LIGHTS_STATE",    0x322DBCF7D628E999ull};

void Log(const char* text) {
    if (g_host) g_host->log(g_host->ctx, VISE_LOG_INFO, vise_str_view_t{text, strlen(text)});
}

bool Call(const Native& n, std::initializer_list<uint64_t> args, vise_native_ctx_v1& c) {
    if (g_broken) return false;
    memset(&c, 0, sizeof(c));
    c.size = sizeof(c);
    c.arg_count = (uint32_t)args.size();
    uint32_t i = 0;
    for (uint64_t a : args) c.args[i++] = a;
    if (g_host->invoke_native(g_host->ctx, n.hash, &c) != VISE_OK) {
        g_broken = true;
        char buf[160]; sprintf_s(buf, "RoofLightSync: stopped, %s failed", n.name); Log(buf);
        return false;
    }
    return true;
}

// ------------------------------------------ the game's own list of groups --
constexpr uintptr_t kRvaGroupCount  = 0x0763B514;    // build 1.0.2.1
constexpr uintptr_t kRvaGroupHashes = 0x0763B528;
uintptr_t g_gameBase = 0;
uint32_t g_hashes[64];
int g_hashCount = 0;

bool ReadBlock(uintptr_t a, void* out, size_t n) {
    __try { memcpy(out, (const void*)a, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Every registered group; our own short list if the game's one cannot be read.
void LoadGroups() {
    uint32_t count = 0;
    uintptr_t list = 0;
    if (g_gameBase && ReadBlock(g_gameBase + kRvaGroupCount, &count, sizeof(count)) && count > 0 && count <= 64 &&
        ReadBlock(g_gameBase + kRvaGroupHashes, &list, sizeof(list)) && list &&
        ReadBlock(list, g_hashes, count * sizeof(uint32_t))) {
        g_hashCount = (int)count;
    }
}

constexpr uint32_t kFogHash = 0x9A7EC23Cu;

void SwitchLamp(const Handle& veh, uint32_t hash, bool on) {
    vise_native_ctx_v1 c;
    Call(N_SET_LIGHT, {veh.lo, veh.hi, hash, on ? 1u : 0u, 0, 0}, c);
}

// The light bar: groups 3 and 4 of the game's list ("unknown 4" is left alone).
void SwitchBar(const Handle& veh, bool on) {
    if (g_hashCount <= 4) return;
    for (int i = 3; i <= 4; i++) {
        if (g_hashes[i] == kFogHash) continue;
        SwitchLamp(veh, g_hashes[i], on);
    }
}

void VISE_CALL Script(void*) {
    Handle veh;
    int bar = -1;
    bool loaded = false;
    ULONGLONG lastWatch = 0;
    while (g_running.load()) {
        g_host->script_wait(g_host->ctx, 0);
        if (g_broken) continue;
        const ULONGLONG now = GetTickCount64();
        if (now - lastWatch < 500) continue;      // check the high beams twice a second
        lastWatch = now;

        vise_native_ctx_v1 c;
        if (!Call(N_PLAYER_PED, {}, c)) continue;
        Handle me{c.returns[0], c.returns[1]};
        if (!me.valid() || !Call(N_VEH_USING, {me.lo, me.hi, 0}, c)) continue;
        Handle mine{c.returns[0], c.returns[1]};
        if (!mine.valid()) { veh = Handle{}; continue; }       // so getting back in counts again
        if (!loaded) { LoadGroups(); loaded = true; veh = Handle{}; }
        if (!(mine == veh)) {
            veh = mine;
            bar = -1;
        }
        if (!Call(N_GET_LIGHT, {veh.lo, veh.hi, 0xE3A0BAC9u}, c)) continue;      // high beams
        const int lit = (c.returns[0] & 0xFF) ? 1 : 0;
        if (lit != bar) { bar = lit; SwitchBar(veh, lit != 0); }
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (!vise_host_compatible(host) || !info) return VISE_ERR_ABI_MISMATCH;
    g_host = host;
    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR; info->abi_minor = VISE_ABI_MINOR;
    static const char kName[] = "RoofLightSync", kVer[] = "0.1.0", kAuthor[] = "Kainey";
    info->name = {kName, sizeof(kName) - 1}; info->version = {kVer, sizeof(kVer) - 1}; info->author = {kAuthor, sizeof(kAuthor) - 1};
    vise_target_image_info_v1 ti{}; ti.size = sizeof(ti);
    if (host->target_image(host->ctx, &ti) == VISE_OK) g_gameBase = (uintptr_t)ti.base_address;
    if (ti.build.len &&
        !(ti.build.len == 7 && memcmp(ti.build.data, "1.0.2.1", 7) == 0)) {
        Log("RoofLightSync: game build is not 1.0.2.1; not starting");
        return VISE_ERR_NOT_SUPPORTED;
    }
    if (host->register_script(host->ctx, Script, nullptr, &g_script) != VISE_OK) return VISE_ERR_UNAVAILABLE;
    Log("RoofLightSync 0.1.0 by Kainey loaded");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    g_running = false;
    if (host && vise_handle_valid(g_script)) host->unregister_script(host->ctx, g_script);
    g_host = nullptr;
}
