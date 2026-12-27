// JetBlast.asi by Kainey - stronger blast behind planes, VISE (GTA VI 1.0.2.1), separate from the other mods.
// Copyright (c) 2026 Kainey. Written with assistance from Claude (Anthropic).
//   - BlastPower=1.0 is the game as it is: the mod adds no blast. Above 1.0 it adds a push behind
//     every jet (airliners, fighter, private jets) whose engines are running (cars, pedestrians, you).
//   - JetBlast.ini is read once, when the mod is loaded (game start).
// NOT tested in game.
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include "vise.h"

namespace {

constexpr float     kTurn    = 2.f;   // how strongly uneven pushes turn things
constexpr float     kTurnMax = 4.f;   // rad/s, so nothing turns absurdly fast
constexpr float     kCore     = 0.3f;  // straight core, as a part of the first circle of the cone
constexpr float     kEdgeFade = 0.7f;  // part of the force lost at the edge of a blast cone
constexpr float     kSpread   = 0.25f; // sideways part at the edge: the same slope as the cone
constexpr float     kPush   = 10.f;   // m/s2 added next to the plane for each 1.0 above 1.0
constexpr float     kLift   = 0.25f;  // part of the intake pull that goes upwards
constexpr ULONGLONG kTickMs = 50;

const vise_host_api_v1* g_host = nullptr;
vise_handle_t g_script{};
std::atomic<bool> g_running{true};
bool g_broken = false;

struct Handle {
    uint64_t lo = 0, hi = 0;
    bool valid() const { return lo || hi; }
    bool operator==(const Handle& o) const { return lo == o.lo && hi == o.hi; }
};
struct V3 { float x = 0.f, y = 0.f, z = 0.f; };
struct Native { const char* name; uint64_t hash; };

Native N_PLAYER_PED {"PLAYER::PLAYER_PED_ID",                        0x6471F11FF69D8A77ull};
Native N_VEH_USING  {"PED::GET_VEHICLE_PED_IS_USING",                0xE5D157829F6B52FEull};
Native N_IN_VEHICLE {"PED::IS_PED_IN_ANY_VEHICLE",                   0xE2DA35F466854298ull};
Native N_NEAR_VEH   {"PED::GET_PED_NEARBY_VEHICLES",                 0x05DEF27D30079634ull};
Native N_NEAR_PED   {"PED::GET_PED_NEARBY_PEDS",                     0x8173B594DC070A03ull};
Native N_MODEL      {"ENTITY::GET_ENTITY_MODEL",                     0x6DEF2C9A2589560Cull};
Native N_IS_PLANE   {"VEHICLE::IS_THIS_MODEL_A_PLANE",               0x535078529427C5E3ull};
Native N_ENG_RUN    {"VEHICLE::GET_IS_VEHICLE_ENGINE_RUNNING",       0xD33613CFE552CF8Aull};
Native N_COORDS     {"ENTITY::GET_ENTITY_COORDS",                    0x6C660BB25792A0F9ull};
Native N_ROTATION   {"ENTITY::GET_ENTITY_ROTATION",                  0x3CD34B701F635079ull};
Native N_FORCE      {"ENTITY::APPLY_FORCE_TO_ENTITY_CENTER_OF_MASS", 0xACCB24C8CE258313ull};
Native N_IS_RAGDOLL {"PED::IS_PED_RAGDOLL",                          0xA7E3A4AAB81B1688ull};
Native N_EXISTS     {"ENTITY::DOES_ENTITY_EXIST",                   0xD1F0E9882BD42914ull};
Native N_PROBE      {"SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE", 0x5CE1AA79C886F927ull};
Native N_RESULT     {"SHAPETEST::GET_SHAPE_TEST_RESULT",             0xAEF704E212175383ull};
Native N_PHYSICS    {"PHYSICS::ACTIVATE_PHYSICS",                    0x0F1DF8CF8EFCEE52ull};
Native N_CAN_RAG    {"PED::SET_PED_CAN_RAGDOLL",                     0xA95AB1D54ED7C88Full};
Native N_UNBLOCK    {"PED::CLEAR_RAGDOLL_BLOCKING_FLAGS",            0x302FF5B42792EFE0ull};
Native N_VEL_GET    {"ENTITY::GET_ENTITY_VELOCITY",                  0x27306B56B7FA2D4Eull};
Native N_VEL_SET    {"ENTITY::SET_ENTITY_VELOCITY",                  0x91692E90E3664484ull};
Native N_RPM        {"VEHICLE::GET_VEHICLE_ENVEFF_SCALE",          0xC69FD0AC27EBDCDCull};  // really the engine RPM
Native N_SPIN_GET   {"ENTITY::GET_ENTITY_ROTATION_VELOCITY",         0x9749C5EA51F1FB46ull};
Native N_SPIN_SET   {"ENTITY::SET_ENTITY_ANGULAR_VELOCITY",          0x6C024422F1CAC1EAull};
Native N_CAM_POS    {"CAMERA::GET_FINAL_RENDERED_CAM_COORD",       0x13D4BE90ACAD1FDAull};
Native N_CAM_ROT    {"CAMERA::GET_FINAL_RENDERED_CAM_ROT",         0x7A22D9359FD97A42ull};   // radians
Native N_CAM_FOV    {"CAMERA::GET_FINAL_RENDERED_CAM_FOV",         0xE1AF7095FB508868ull};
Native N_RAGDOLL    {"PED::_REQUEST_RAGDOLL_FOR_PED",                0x54B629567F80CD9Aull};

void Log(const char* text) { if (g_host) g_host->log(g_host->ctx, VISE_LOG_INFO, {text, strlen(text)}); }

bool Call(const Native& n, std::initializer_list<uint64_t> args, vise_native_ctx_v1& c) {
    if (g_broken) return false;
    memset(&c, 0, sizeof(c));
    c.size = sizeof(c);
    c.arg_count = (uint32_t)args.size();
    uint32_t i = 0;
    for (uint64_t a : args) c.args[i++] = a;
    if (g_host->invoke_native(g_host->ctx, n.hash, &c) != VISE_OK) {
        g_broken = true;
        char buf[160]; sprintf_s(buf, "JetBlast: stopped, %s failed", n.name); Log(buf);
        return false;
    }
    return true;
}

// ------------------------------------------------------- nearby arrays ---
// The script array GET_PED_NEARBY_VEHICLES hands back (see the top of the file).
constexpr uint32_t kArrCount = 0x08, kArrCap = 0x0C, kArrStride = 0x10, kArrFlags = 0x14, kArrData = 0x28;
constexpr uint32_t kArrMax = 512;

bool ReadBlock(uintptr_t a, void* out, size_t n) {
    __try { memcpy(out, (const void*)a, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Copies up to `max` handles out of the array at `arr`; -1 when it does not look like one.
int ReadHandleArray(uintptr_t arr, Handle* out, int max) {
    if (arr < 0x10000) return -1;
    uint8_t head[0x28];
    if (!ReadBlock(arr, head, sizeof(head))) return -1;
    uint32_t count, cap, stride; memcpy(&count, head + kArrCount, 4); memcpy(&cap, head + kArrCap, 4); memcpy(&stride, head + kArrStride, 4);
    if (stride != 16 || (head[kArrFlags] & 1) || count > cap || cap > kArrMax) return -1;
    int n = (int)count < max ? (int)count : max;
    if (n > 0 && !ReadBlock(arr + kArrData, out, (size_t)n * sizeof(Handle))) return -1;
    return n;
}

// -------------------------------------------------------------------- ini ---
char  g_ini[MAX_PATH] = "";
float g_power = 1.f;
constexpr float g_range = 60.f, g_suctionReach = 30.f;   // length of a cone with none of its own
float g_spinPower = 1.f, g_tipPower = 1.f;
float g_suction = 0.f;
bool  g_showZone = false;
bool  g_planeBack[32];                        // backing up: neither blast nor suction
float g_planeGas[32];
float g_planeStart[32][2], g_planeBase[32];  // where the blast/intake begin, and the cone radius there
// Cones placed by hand, one set per plane model, kept in JetBlast_cones.ini.
struct Cone { float side, height, back, radius, range = 0.f; };   // side > 0 = left wing; range 0 = the ini value
struct Layout { uint64_t model = 0; int n = 0; Cone c[8]; int ns = 0; Cone s[8]; };   // c = blast, s = suction
Layout g_layouts[8];
int g_nextLayout = 0;
std::atomic<bool> g_edit{false};
int   g_selected = 0;
bool  g_editIntake = false;                            // which of the two sets the keys move
float g_planeRange[32];                                // own length of a cone, 0 = the ini value
int g_planeKind[32];                                   // 1 = blast, 2 = suction, 3 = both
uint64_t g_editModel = 0;                              // model of the jet closest to the player
Handle g_editPlane;
uint64_t g_planeModel[32];
int g_planeCone[32];                         // 0..1, share of the suction each jet gets
vise_handle_t g_hud{};
bool  g_player = true, g_peds = true, g_objects = true;

float IniFloat(const char* key, float def) {
    char buf[32] = "";
    GetPrivateProfileStringA("Options", key, "", buf, sizeof(buf), g_ini);
    for (char* p = buf; *p; ++p) if (*p == ',') *p = '.';
    return buf[0] ? (float)atof(buf) : def;
}

// The settings, each with its description under it. An ini without the marker line (none yet, or an
// older one) is written again, keeping the values it had.
void WriteIni() {
    constexpr const char* kMarker = "; layout 3";
    FILE* f = nullptr;
    if (fopen_s(&f, g_ini, "r") == 0 && f) {
        char text[4096] = "";
        text[fread(text, 1, sizeof(text) - 1, f)] = 0;
        fclose(f);
        if (strstr(text, kMarker)) return;
    }
    struct Setting { const char* key; const char* def; const char* about; };
    static const Setting settings[] = {
        {"BlastPower", "100", "; Blast behind the engines at full revs. Default 100. 1.0 = the game as it is. No maximum.\n"
                              "; At idle the mod adds nothing; in between it rises with the engine RPM.\n"},
        {"SuctionPower", "50", "; Air intake: pulls towards the engine from the front, following the RPM. Default 50. 0 = off. Maximum 50.\n"},
        {"SpinPower", "1.0", "; How much the blast turns things round (flat rotation), from where the cone catches them.\n"
                             "; 1.0 = normal, 0 = none, maximum 10.\n"},
        {"TipPower", "10.0", "; How much the blast tips things over: the side facing the engine lifts.\n"
                            "; Default 10. 1.0 = normal, 0 = none, maximum 10.\n"},
        {"AffectPlayer", "1", "; 1 = you and the vehicle you drive are pushed too, 0 = never.\n"},
        {"AffectPedestrians", "1", "; 1 = pedestrians are knocked down and pushed, 0 = left alone.\n"},
        {"AffectObjects", "1", "; 1 = loose objects are pushed too, 0 = left alone.\n"},
        {"ShowZone", "0", "; 1 = shows the zones on screen: orange = blast, blue = intake. 0 = hidden.\n"},
    };
    constexpr int kCount = sizeof(settings) / sizeof(settings[0]);
    char values[kCount][32];
    for (int i = 0; i < kCount; ++i)
        GetPrivateProfileStringA("Options", settings[i].key, settings[i].def, values[i], sizeof(values[i]), g_ini);
    if (fopen_s(&f, g_ini, "w") != 0 || !f) return;
    fprintf(f, "; JetBlast by Kainey - BETA 2. Read when the game starts: restart it after a change.\n%s\n[Options]\n", kMarker);
    for (int i = 0; i < kCount; ++i) fprintf(f, "\n%s=%s\n%s", settings[i].key, values[i], settings[i].about);
    fclose(f);
    char msg[MAX_PATH + 40]; sprintf_s(msg, "JetBlast: ini written: %s", g_ini); Log(msg);
}

void FindIni() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)&g_running, &self)) return;
    if (!GetModuleFileNameA(self, g_ini, MAX_PATH)) return;
    // VISE loads plugins from copies in Plugins\\.vise-hot, with numbers added to the name
    // (JetBlast.19.29.352.asi). The ini goes in Plugins, always under the same name.
    char* slash = strrchr(g_ini, '\\');
    if (!slash) { g_ini[0] = 0; return; }
    *slash = 0;
    char* hot = strrchr(g_ini, '\\');
    if (hot && strcmp(hot, "\\.vise-hot") == 0) *hot = 0;
    const char kName[] = "\\JetBlast.ini";
    const size_t len = strlen(g_ini);
    if (len + sizeof(kName) > MAX_PATH) { g_ini[0] = 0; return; }
    memcpy(g_ini + len, kName, sizeof(kName));
    WriteIni();
}

void ReadIni() {
    if (!g_ini[0]) return;
    float p = IniFloat("BlastPower", 100.f);
    p = !std::isfinite(p) || p < 1.f ? 1.f : p;            // no upper limit
    if (p != g_power) { char b[64]; sprintf_s(b, "JetBlast: BlastPower = %.2f", p); Log(b); }
    g_power = p;
    g_player = GetPrivateProfileIntA("Options", "AffectPlayer", 1, g_ini) != 0;
    g_peds = GetPrivateProfileIntA("Options", "AffectPedestrians", 1, g_ini) != 0;
    g_objects = GetPrivateProfileIntA("Options", "AffectObjects", 1, g_ini) != 0;
    const float sp = IniFloat("SuctionPower", 50.f);
    g_suction = !std::isfinite(sp) || sp < 0.f ? 0.f : sp > 50.f ? 50.f : sp;
    const float spin = IniFloat("SpinPower", 1.f);
    g_spinPower = !std::isfinite(spin) || spin < 0.f ? 0.f : spin > 10.f ? 10.f : spin;
    const float tip = IniFloat("TipPower", 10.f);
    g_tipPower = !std::isfinite(tip) || tip < 0.f ? 0.f : tip > 10.f ? 10.f : tip;
    g_showZone = GetPrivateProfileIntA("Options", "ShowZone", 0, g_ini) != 0;
    // EditCones is not listed in the ini: adding EditCones=1 by hand opens the cone editor.
    g_edit = GetPrivateProfileIntA("Options", "EditCones", 0, g_ini) != 0;
    for (Layout& l : g_layouts) l = Layout{};                    // read the cones file again
}

// ------------------------------------------------------------------ world ---
alignas(16) uint64_t g_arrayOut = 0;
Handle g_cars[65], g_walkers[64], g_planes[32];
V3 g_planePos[32], g_planeDir[32];
int g_planeCount = 0;

bool ReadV3(const Native& n, std::initializer_list<uint64_t> args, V3& out) {
    vise_native_ctx_v1 c;
    if (!Call(n, args, c)) return false;
    memcpy(&out, c.returns, sizeof(out));
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}
bool Yes(const Native& n, const Handle& h) { vise_native_ctx_v1 c; return Call(n, {h.lo, h.hi}, c) && (c.returns[0] & 0xFF); }

// Only the jets. Keys of the game's models; propeller planes are left alone.
constexpr uint64_t kPulsebike = 0x036FE6FD0A3959A0ull;       // a motorcycle, treated like the jets

bool IsJet(uint64_t model) {
    constexpr uint64_t kJets[] = {
        0x719E595BD68E4625ull,   // jet    (airliner)
        0xC4B9356855245200ull,   // jet2   (airliner)
        0x6C0088BE0B1440A1ull,   // lazer  (fighter)
        0xA12D0ADFB58E0BC1ull,   // shamal (private jet)
        0xE083106878133705ull,   // nimbus (private jet)
        kPulsebike,
    };
    for (uint64_t k : kJets) if (k == model) return true;
    return false;
}

bool ConesPath(char (&path)[MAX_PATH]) {
    const size_t len = strlen(g_ini);                    // ...\\JetBlast.ini
    if (len < 4 || len + 8 >= MAX_PATH) return false;
    memcpy(path, g_ini, len - 4);
    memcpy(path + len - 4, "_cones.ini", 11);
    return true;
}

// Cones placed in game by Kainey with the editor: {side, height, back, radius, range}.
const Layout kBuiltIn[] = {
    // pulsebike: blast only, its engines are too small to suck anything in
    {0x036FE6FD0A3959A0ull, 1, {{0.00f, -0.50f, 1.00f, 0.50f, 10.00f}},
     0, {}},
    // jet (airliner)
    {0x719E595BD68E4625ull, 4, {{14.00f, -7.00f, -7.75f, 1.25f, 40.00f}, {23.00f, -6.25f, 0.75f, 1.25f, 32.00f}, {-23.00f, -6.25f, 0.75f, 1.25f, 32.00f}, {-14.00f, -7.00f, -7.75f, 1.25f, 40.00f}},
     4, {{-14.00f, -7.25f, -11.50f, 1.25f, 24.00f}, {-22.75f, -6.75f, -3.00f, 1.25f, 32.00f}, {14.00f, -7.25f, -11.50f, 1.25f, 24.00f}, {22.75f, -6.75f, -3.00f, 1.25f, 32.00f}}},
    // jet2 (airliner)
    {0xC4B9356855245200ull, 2, {{7.50f, -1.25f, -3.00f, 1.25f, 26.00f}, {-7.50f, -1.25f, -3.00f, 1.25f, 26.00f}},
     2, {{7.25f, -1.50f, -7.00f, 1.25f, 16.00f}, {-7.25f, -1.50f, -7.00f, 1.25f, 16.00f}}},
    // lazer (fighter)
    {0x6C0088BE0B1440A1ull, 1, {{0.00f, 0.25f, 6.25f, 0.50f, 22.00f}},
     1, {{0.00f, -0.50f, -4.00f, 0.50f, 10.00f}}},
    // shamal (private jet)
    {0xA12D0ADFB58E0BC1ull, 2, {{1.50f, 0.75f, 4.75f, 0.50f, 10.00f}, {-1.50f, 0.75f, 4.75f, 0.50f, 10.00f}},
     2, {{1.75f, 0.75f, 2.00f, 0.50f, 10.00f}, {-1.75f, 0.75f, 2.00f, 0.50f, 10.00f}}},
    // nimbus (private jet)
    {0xE083106878133705ull, 2, {{1.50f, 1.00f, 6.75f, 0.50f, 10.00f}, {-1.50f, 1.00f, 6.75f, 0.50f, 10.00f}},
     2, {{-1.50f, 1.00f, 2.75f, 0.50f, 10.00f}, {1.50f, 1.00f, 2.75f, 0.50f, 10.00f}}},
};

Layout& LayoutOf(uint64_t model) {
    for (Layout& l : g_layouts) if (l.model == model) return l;
    Layout& l = g_layouts[g_nextLayout];
    g_nextLayout = (g_nextLayout + 1) % 8;
    l = Layout{model};
    char path[MAX_PATH], section[24], key[12], text[96];
    if (!ConesPath(path)) path[0] = 0;
    sprintf_s(section, "%016llX", (unsigned long long)model);
    auto load = [&](const char* prefix, Cone* set, int& n) {
        for (int i = 0; i < 8; ++i) {
            sprintf_s(key, "%s%d", prefix, i + 1);
            GetPrivateProfileStringA(section, key, "", text, sizeof(text), path);
            Cone c;
            char* at = text;
            float* into[5] = {&c.side, &c.height, &c.back, &c.radius, &c.range};
            int got = 0;
            for (; got < 5; ++got) {
                char* end = nullptr;
                *into[got] = strtof(at, &end);
                if (end == at || !std::isfinite(*into[got])) { *into[got] = 0.f; break; }
                at = end;
            }
            if (got >= 4) set[n++] = c;
        }
    };
    load("Cone", l.c, l.n);
    load("Suction", l.s, l.ns);
    for (const Layout& built : kBuiltIn) {                      // nothing in the file: the built-in cones
        if (built.model != model) continue;
        if (!l.n) { l.n = built.n; memcpy(l.c, built.c, sizeof(l.c)); }
        if (!l.ns) { l.ns = built.ns; memcpy(l.s, built.s, sizeof(l.s)); }
    }
    return l;
}

void SaveLayout(const Layout& l) {
    char path[MAX_PATH], section[24], key[12], text[96];
    if (!ConesPath(path)) return;
    sprintf_s(section, "%016llX", (unsigned long long)l.model);
    auto save = [&](const char* prefix, const Cone* set, int n) {
        for (int i = 0; i < 8; ++i) {
            sprintf_s(key, "%s%d", prefix, i + 1);
            if (i < n) sprintf_s(text, "%.2f %.2f %.2f %.2f %.1f", set[i].side, set[i].height, set[i].back, set[i].radius, set[i].range);
            WritePrivateProfileStringA(section, key, i < n ? text : nullptr, path);
        }
    };
    save("Cone", l.c, l.n);
    save("Suction", l.s, l.ns);
}

void AddPlane(const Handle& h) {
    if (g_planeCount > 16) return;                               // room for eight blast and eight suction cones
    vise_native_ctx_v1 c;
    if (!Call(N_MODEL, {h.lo, h.hi}, c)) return;
    const uint64_t model = c.returns[0];                        // full 64-bit model key
    if (!IsJet(model)) return;
    if (model != kPulsebike && (!Call(N_IS_PLANE, {model}, c) || !(c.returns[0] & 0xFF))) return;
    if (!g_edit && !Yes(N_ENG_RUN, h)) return;                  // the editor works on parked jets too
    V3 p, f;
    V3 rot;                                                     // radians: x = pitch, z = heading
    if (!ReadV3(N_COORDS, {h.lo, h.hi, 0}, p) || !ReadV3(N_ROTATION, {h.lo, h.hi, 2}, rot)) return;
    f = {-std::sin(rot.z) * std::cos(rot.x), std::cos(rot.z) * std::cos(rot.x), std::sin(rot.x)};
    // Engine RPM drives both blast and intake. Read in game by Kainey: idle and full for each kind of jet.
    float gas = 1.f;
    {
        const bool lazer = model == 0x6C0088BE0B1440A1ull;
        float idle = lazer ? 0.25f : 975.f, full = lazer ? 1.f : 6500.f;
        float rpm = 0.f;
        if (Call(N_RPM, {h.lo, h.hi}, c)) memcpy(&rpm, c.returns, 4);
        if (model == kPulsebike) { idle = 1100.f; full = 6500.f; }   // read in game by Kainey
        // Unreadable (-1) or at idle: the game as it is.
        gas = !std::isfinite(rpm) || rpm <= idle * 1.02f ? 0.f : rpm >= full ? 1.f : (rpm - idle) / (full - idle);
        static ULONGLONG nextLog = 0;
        if (GetTickCount64() >= nextLog) {
            nextLog = GetTickCount64() + 3000;
            char buf[128]; sprintf_s(buf, "JetBlast: engine %.2f RPM, push at %.0f%%", rpm, gas * 100.f); Log(buf);
        }
    }
    V3 v;                                                       // backing up is noted below
    const bool back = ReadV3(N_VEL_GET, {h.lo, h.hi, 0xFFFFFFFFull}, v) && v.x * f.x + v.y * f.y + v.z * f.z < -0.3f;
    int kinds = 3;
    auto add = [&](const V3& at, float blastStart, float intakeStart, float base) {
        g_planeKind[g_planeCount] = kinds;
        g_planeBack[g_planeCount] = back;
        g_planeGas[g_planeCount] = gas;
        g_planeStart[g_planeCount][0] = blastStart; g_planeStart[g_planeCount][1] = intakeStart;
        g_planeBase[g_planeCount] = base;
        g_planeRange[g_planeCount] = 0.f;
        g_planeModel[g_planeCount] = model; g_planeCone[g_planeCount] = -1;
        g_planes[g_planeCount] = h; g_planePos[g_planeCount] = at; g_planeDir[g_planeCount] = f;
        ++g_planeCount;
    };
    const float flat = std::sqrt(f.x * f.x + f.y * f.y);
    const Layout& placed = LayoutOf(model);
    if (flat < 0.1f) { add(p, 8.f, 6.f, 6.f); return; }
    const V3 side{-f.y / flat, f.x / flat, 0.f};                 // towards the left wing
    const V3 up{-(f.z * side.y), f.z * side.x, f.x * side.y - f.y * side.x};
    auto byHand = [&](const Cone* set, int n) {
        for (int i = 0; i < n; ++i) {
            const Cone& k = set[i];
            add({p.x + side.x * k.side + up.x * k.height - f.x * k.back,
                 p.y + side.y * k.side + up.y * k.height - f.y * k.back,
                 p.z + up.z * k.height - f.z * k.back}, 0.f, 0.f, k.radius);
            g_planeCone[g_planeCount - 1] = i;
            g_planeRange[g_planeCount - 1] = k.range;
        }
    };
    const bool noIntake = model == kPulsebike;                    // no suction, whatever the cones file says
    if (placed.ns || noIntake) kinds = 1;                                    // suction cones have their own places
    byHand(placed.c, placed.n);
    if (placed.ns && !noIntake) { kinds = 2; byHand(placed.s, placed.ns); }
}

float BlastReach(int i) { return (g_planeRange[i] > 0.f ? g_planeRange[i] : g_range); }
float SuctionReach(int i) { return (g_planeRange[i] > 0.f ? g_planeRange[i] : g_suctionReach); }

int g_hit = -1;                                                // blast cone that caught the last thing asked

// What cone i blows at point p. False outside the cone.
bool FlowAt(int i, const V3& p, V3& push) {
    if (g_planeBack[i] || !(g_planeKind[i] & 1) || g_power <= 1.f || g_planeGas[i] <= 0.f) return false;
    const V3 o = g_planePos[i], f = g_planeDir[i];
    const float rx = p.x - o.x, ry = p.y - o.y, rz = p.z - o.z;
    const float behind = -(rx * f.x + ry * f.y + rz * f.z);
    if (behind < g_planeStart[i][0] || behind > BlastReach(i)) return false;
    const float side2 = rx * rx + ry * ry + rz * rz - behind * behind;
    const float width = g_planeBase[i] + behind * 0.25f;         // the blast widens going back
    if (side2 > width * width) return false;
    // A narrow core pushes straight and at full strength; from there out to the edge it opens and fades.
    const float core = g_planeBase[i] * kCore;
    float edge = (std::sqrt(side2 > 0.f ? side2 : 0.f) - core) / (width - core);
    edge = edge < 0.f ? 0.f : edge > 1.f ? 1.f : edge;
    const float a = (g_power - 1.f) * g_planeGas[i] * kPush * (1.f - 0.7f * behind / BlastReach(i)) * (1.f - kEdgeFade * edge);
    push = {-f.x * a, -f.y * a, -f.z * a};                       // along the plane only, no lift
    const float flat = std::sqrt(f.x * f.x + f.y * f.y);
    if (flat > 0.1f) {
        const float left = (ry * f.x - rx * f.y) / flat;         // > 0 = towards the left wing
        float out = (std::fabs(left) - core) / (width - core);
        out = out < 0.f ? 0.f : out > 1.f ? 1.f : out;
        if (left < 0.f) out = -out;                              // flows outwards, along the lines of the cone
        push.x += -f.y / flat * out * kSpread * a;
        push.y += f.x / flat * out * kSpread * a;
    }
    return true;
}

bool Blast(const Handle& h, V3& push) {
    g_hit = -1;                                                  // only the blast turns things
    for (int i = 0; i < g_planeCount; ++i) if (g_planes[i] == h) return false;
    V3 p;
    if (!ReadV3(N_COORDS, {h.lo, h.hi, 0}, p)) return false;
    for (int i = 0; i < g_planeCount; ++i) {
        if (g_planeBack[i]) continue;
        const V3 o = g_planePos[i], f = g_planeDir[i];
        const float rx = p.x - o.x, ry = p.y - o.y, rz = p.z - o.z;
        const float behind = -(rx * f.x + ry * f.y + rz * f.z);
        const float side2 = rx * rx + ry * ry + rz * rz - behind * behind;
        const float front = -behind;
        if ((g_planeKind[i] & 2) && g_suction > 0.f && g_planeGas[i] > 0.f && front > g_planeStart[i][1] && front <= SuctionReach(i)) {      // the intake, in front
            const float wide = g_planeBase[i] + front * 0.25f;
            const float dx = f.x * g_planeStart[i][1] - rx, dy = f.y * g_planeStart[i][1] - ry, dz = f.z * g_planeStart[i][1] - rz;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (side2 > wide * wide || d < 1.f) continue;
            const float a = g_suction * g_planeGas[i] * kPush * (1.f - 0.7f * front / SuctionReach(i));
            push = {dx / d * a, dy / d * a, dz / d * a + a * kLift};
            return true;
        }
        if (FlowAt(i, p, push)) { g_hit = i; return true; }
    }
    return false;
}

// Turning comes from the cone itself: the flow is taken at four points of the thing (half sizes in
// metres, a little above its centre), and their uneven pushes add to the turning already under way.
void Turn(const Handle& h, float halfW, float halfL, float height, float dt) {
    if (g_hit < 0) return;
    V3 at, rot, w;
    if (!ReadV3(N_COORDS, {h.lo, h.hi, 0}, at) || !ReadV3(N_ROTATION, {h.lo, h.hi, 2}, rot)) return;
    const float c0 = std::cos(rot.z), s0 = std::sin(rot.z);
    float tx = 0.f, ty = 0.f, tz = 0.f;
    for (int k = 0; k < 4; ++k) {
        const float side = k & 1 ? halfW : -halfW, along = k & 2 ? halfL : -halfL;
        const V3 r{c0 * side - s0 * along, s0 * side + c0 * along, height};
        V3 f;
        if (!FlowAt(g_hit, {at.x + r.x, at.y + r.y, at.z + r.z}, f)) continue;
        tx += r.y * f.z - r.z * f.y;
        ty += r.z * f.x - r.x * f.z;
        tz += r.x * f.y - r.y * f.x;
    }
    float inertia = (halfW * halfW + halfL * halfL) / 2.f;
    if (inertia < 1.f) inertia = 1.f;
    const float gain = kTurn / inertia / 4.f * dt;
    if (std::fabs(tx) + std::fabs(ty) + std::fabs(tz) < 0.1f || !ReadV3(N_SPIN_GET, {h.lo, h.hi}, w)) return;
    auto limit = [](float x) { return x < -kTurnMax ? -kTurnMax : x > kTurnMax ? kTurnMax : x; };
    float v[4] = {limit(w.x + tx * gain * g_tipPower), limit(w.y + ty * gain * g_tipPower),
                  limit(w.z + tz * gain * g_spinPower), 0.f};
    uint64_t cell[2];
    memcpy(cell, v, sizeof(cell));
    vise_native_ctx_v1 c;
    Call(N_SPIN_SET, {h.lo, h.hi, cell[0], cell[1]}, c);
}

void Push(const Handle& h, const V3& a, float dt) {
    float v[4] = {a.x * dt, a.y * dt, a.z * dt, 0.f};          // speed added during this tick
    uint64_t cell[2];
    memcpy(cell, v, sizeof(cell));
    vise_native_ctx_v1 c;
    // entity, impulse, vector, unused slot, world direction, scaled by mass, last flag
    Call(N_FORCE, {h.lo, h.hi, 1, cell[0], cell[1], 0, 0, 1, 0}, c);
}

// true when the body is limp (or has just been accepted as such)
bool KnockDown(const Handle& ped) {
    if (Yes(N_IS_RAGDOLL, ped)) return true;                    // already limp: do not restart it
    vise_native_ctx_v1 c;
    if (!Call(N_CAN_RAG, {ped.lo, ped.hi, 1}, c)) return false; // some characters have ragdoll switched off
    if (!Call(N_UNBLOCK, {ped.lo, ped.hi, 0x1FFFFF}, c)) return false;
    alignas(16) static uint8_t params[0x80];
    memset(params, 0, sizeof(params));
    const uint32_t type = 0x4349E22Bu;                          // joaat("relax"): limp body ("script" left a T-pose)
    const int32_t lo = 1000, hi = 2000;
    memcpy(params, &type, 4); memcpy(params + 4, &lo, 4); memcpy(params + 8, &hi, 4);
    if (!Call(N_RAGDOLL, {ped.lo, ped.hi, (uint64_t)(uintptr_t)params}, c)) return false;
    const bool accepted = (c.returns[0] & 0xFF) != 0;
    static ULONGLONG nextLog = 0;
    if (GetTickCount64() >= nextLog) {
        nextLog = GetTickCount64() + 3000;
        Log(accepted ? "JetBlast: ragdoll accepted" : "JetBlast: ragdoll refused by the game");
    }
    return accepted;
}

// Bodies keep their own speed here: the game drops it once nothing pushes them any more.
struct Flyer { Handle h; float x = 0.f, y = 0.f; ULONGLONG pushedAt = 0; };
Flyer g_flyers[64];
constexpr ULONGLONG kCoastMs = 1500;    // how long a body keeps flying after leaving the blast

void SetVelocity(const Handle& h, float x, float y, float z) {
    float v[4] = {x, y, z, 0.f};
    uint64_t cell[2];
    memcpy(cell, v, sizeof(cell));
    vise_native_ctx_v1 c;
    Call(N_VEL_SET, {h.lo, h.hi, cell[0], cell[1]}, c);
}

void Fly(const Handle& h, const V3& a, float dt) {
    const ULONGLONG t = GetTickCount64();
    Flyer* f = nullptr;
    for (Flyer& e : g_flyers) if (e.h == h) { f = &e; break; }
    if (!f) for (Flyer& e : g_flyers) if (t - e.pushedAt > kCoastMs) { f = &e; *f = Flyer{h}; break; }
    V3 now;
    if (!f || !ReadV3(N_VEL_GET, {h.lo, h.hi, 0xFFFFFFFFull}, now)) return;
    if (t - f->pushedAt > 200) { f->x = now.x; f->y = now.y; }
    f->x = f->x * (1.f - 0.8f * dt) + a.x * dt;
    f->y = f->y * (1.f - 0.8f * dt) + a.y * dt;
    f->pushedAt = t;
    SetVelocity(h, f->x, f->y, now.z + a.z * dt);
}

// Bodies that have just left the blast carry on, slowing down.
void Coast(float dt) {
    const ULONGLONG t = GetTickCount64();
    for (Flyer& f : g_flyers) {
        if (!f.h.valid() || t - f.pushedAt < kTickMs || t - f.pushedAt > kCoastMs) continue;
        V3 now;
        if (!Yes(N_EXISTS, f.h) || !Yes(N_IS_RAGDOLL, f.h) || !ReadV3(N_VEL_GET, {f.h.lo, f.h.hi, 0xFFFFFFFFull}, now)) {
            f = Flyer{};
            continue;
        }
        f.x *= 1.f - dt;
        f.y *= 1.f - dt;
        SetVelocity(f.h, f.x, f.y, now.z);
    }
}

int List(const Native& n, const Handle& ped, bool peds, Handle* out) {
    vise_native_ctx_v1 c;
    g_arrayOut = 0;
    const uint64_t ptr = (uint64_t)(uintptr_t)&g_arrayOut;
    if (peds ? !Call(n, {ped.lo, ped.hi, ptr, 0xFFFFFFFFull}, c) : !Call(n, {ped.lo, ped.hi, ptr}, c)) return 0;
    const int count = ReadHandleArray((uintptr_t)g_arrayOut, out, 64);  // copied before the next wait
    return count < 0 ? 0 : count;
}

// The game gives no list of nearby objects: lines are cast behind each jet and what they touch is kept.
Handle g_things[48];
int g_thingCount = 0;

uint64_t PackXY(float x, float y) {
    float v[2] = {x, y};
    uint64_t cell;
    memcpy(&cell, v, sizeof(cell));
    return cell;
}
uint64_t AsF(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

void Probe(const Handle& plane, const V3& a, const V3& b) {
    vise_native_ctx_v1 c;
    // 16 = objects only; the plane itself is ignored; 7 = default options
    if (!Call(N_PROBE, {PackXY(a.x, a.y), AsF(a.z), PackXY(b.x, b.y), AsF(b.z), 16, plane.lo, plane.hi, 7}, c)) return;
    const int32_t probe = (int32_t)c.returns[0];
    if (probe == 0) return;
    int32_t hit = 0;
    alignas(16) float pos[4] = {}, normal[4] = {};
    alignas(16) uint64_t entity[2] = {};
    if (!Call(N_RESULT, {(uint64_t)(uint32_t)probe, (uint64_t)(uintptr_t)&hit, (uint64_t)(uintptr_t)pos,
                         (uint64_t)(uintptr_t)normal, (uint64_t)(uintptr_t)entity, 0}, c)) return;
    if ((int32_t)c.returns[0] != 2 || !hit) return;
    const Handle found{entity[0], entity[1]};
    if (!found.valid() || g_thingCount >= 48) return;
    for (int i = 0; i < g_thingCount; ++i) if (g_things[i] == found) return;
    g_things[g_thingCount++] = found;
}

// ground: a height about one metre above the ground, taken from the player on foot.
void FindObjects(bool onFoot, float ground) {
    g_thingCount = 0;
    for (int i = 0; i < g_planeCount && !g_broken; ++i) {
        const V3 o = g_planePos[i], f = g_planeDir[i];
        const float flat = std::sqrt(f.x * f.x + f.y * f.y);
        if (flat < 0.1f) continue;
        const float fx = f.x / flat, fy = f.y / flat;
        const bool level = std::fabs(f.z) < 0.1f;                // tilted planes: lines follow their axis
        const float slope = level ? 0.f : f.z / flat;
        const float heights[4] = {onFoot && level ? ground - 0.6f : o.z - 4.f, onFoot && level ? ground : o.z - 3.f,
                                  o.z - 2.f, o.z - 0.5f};
        for (int side = -3; side <= 3; ++side) {
            for (float z : heights) {
                const float w0 = side * 2.f, w1 = side * (2.f + BlastReach(i) * 0.08f);
                const V3 a{o.x - fx * g_planeStart[i][0] - fy * w0, o.y - fy * g_planeStart[i][0] + fx * w0, z - slope * g_planeStart[i][0]};
                const V3 b{o.x - fx * BlastReach(i) - fy * w1, o.y - fy * BlastReach(i) + fx * w1, z - slope * BlastReach(i)};
                Probe(g_planes[i], a, b);
                if (g_suction > 0.f) {                               // and in front, for the intake
                    const float w2 = side * (2.f + SuctionReach(i) * 0.08f);
                    const V3 c1{o.x + fx * g_planeStart[i][1] - fy * w0, o.y + fy * g_planeStart[i][1] + fx * w0, z + slope * g_planeStart[i][1]};
                    const V3 c2{o.x + fx * SuctionReach(i) - fy * w2, o.y + fy * SuctionReach(i) + fx * w2, z + slope * SuctionReach(i)};
                    Probe(g_planes[i], c1, c2);
                }
            }
        }
    }
}

// A sleeping object ignores the push: it gets one small kick when it first enters the blast.
struct Tap { Handle h; ULONGLONG at = 0; };
Tap g_taps[128];
int g_nextTap = 0;

void WakeOnce(const Handle& h, const V3& a) {
    const ULONGLONG t = GetTickCount64();
    for (const Tap& k : g_taps) if (k.h == h && t - k.at < 5000) return;
    g_taps[g_nextTap] = {h, t};
    g_nextTap = (g_nextTap + 1) % 128;
    vise_native_ctx_v1 c;
    if (!Call(N_PHYSICS, {h.lo, h.hi}, c)) return;               // what the game holds fixed stays fixed
    const float len = std::sqrt(a.x * a.x + a.y * a.y);
    if (len > 0.01f) SetVelocity(h, a.x / len * 2.f, a.y / len * 2.f, 1.f);
}

// ------------------------------------------------------------------ debug ---
// The zones as translucent solids: a filled silhouette with its edges drawn over it.
// The script thread projects them with the camera; the overlay only paints.
constexpr int kSides = 24, kRings = 4, kMaxVolumes = 32;

struct Volume { V3 o, axis, side, up; float from, to, base; bool intake; bool selected = false; };
struct Seg { float u1, v1, u2, v2; };
struct P2 { float x, y; };
struct Shape {
    bool intake = false, selected = false;
    int segs = 0, points = 0;
    Seg seg[(kRings + 1) * kSides + 8];
    P2 point[2 * ((kRings + 1) * kSides + 8)];
};

Volume g_volumes[kMaxVolumes];
int g_volumeCount = 0;
Shape g_shapes[kMaxVolumes];                 // shared with the overlay
int g_shapeCount = 0;
std::mutex g_shapeLock;

void AddVolume(const V3& o, const V3& f, float from, float to, float base, bool intake) {
    const float flat = std::sqrt(f.x * f.x + f.y * f.y);
    if (flat < 0.1f || g_volumeCount >= kMaxVolumes) return;
    const float sign = intake ? 1.f : -1.f;                      // intake in front, blast behind
    const V3 side{-f.y / flat, f.x / flat, 0.f};
    const V3 up{f.y * side.z - f.z * side.y, f.z * side.x - f.x * side.z, f.x * side.y - f.y * side.x};
    g_volumes[g_volumeCount++] = {o, {sign * f.x, sign * f.y, sign * f.z}, side,
                                  {-up.x, -up.y, -up.z}, from, to, base, intake};
}

void BuildZones() {
    g_volumeCount = 0;
    if (g_edit) {
        for (int i = 0; i < g_planeCount; ++i) {
            const bool intake = g_editIntake;
            if (!(g_planeKind[i] & (intake ? 2 : 1))) continue;
            const int before = g_volumeCount;
            AddVolume(g_planePos[i], g_planeDir[i], g_planeStart[i][intake ? 1 : 0], intake ? SuctionReach(i) : BlastReach(i), g_planeBase[i], intake);
            if (g_volumeCount > before)
                g_volumes[before].selected = g_planes[i] == g_editPlane && g_planeCone[i] == g_selected;
        }
        return;
    }
    if (!g_showZone) return;
    for (int i = 0; i < g_planeCount; ++i) {
        if (g_planeBack[i]) continue;
        const V3 o = g_planePos[i], f = g_planeDir[i];
        if (g_planeKind[i] & 1) AddVolume(o, f, g_planeStart[i][0], BlastReach(i), g_planeBase[i], false);
        if ((g_planeKind[i] & 2) && g_suction > 0.f && g_planeGas[i] > 0.f) AddVolume(o, f, g_planeStart[i][1], SuctionReach(i), g_planeBase[i], true);
    }
}

// Called every frame, so that the shapes follow the camera.
void Project() {
    static Shape out[kMaxVolumes];
    int shapes = 0;
    vise_native_ctx_v1 c;
    V3 eye, rot;
    if (g_volumeCount && ReadV3(N_CAM_POS, {}, eye) && ReadV3(N_CAM_ROT, {2}, rot) && Call(N_CAM_FOV, {}, c)) {
        float fov; memcpy(&fov, c.returns, 4);
        if (std::isfinite(fov) && fov > 1.f && fov < 170.f) {
            const float t = std::tan(fov * 0.5f * 0.0174532925f);
            const float sx = std::sin(rot.x), cx = std::cos(rot.x), sy = std::sin(rot.y), cy = std::cos(rot.y),
                        sz = std::sin(rot.z), cz = std::cos(rot.z);
            const V3 right{cz * cy - sz * sx * sy, sz * cy + cz * sx * sy, -cx * sy};
            const V3 fwd{-sz * cx, cz * cx, sx};
            const V3 up{cz * sy + sz * sx * cy, sz * sy - cz * sx * cy, cx * cy};
            auto view = [&](const V3& p) {                       // x right, y up, z forward
                const float x = p.x - eye.x, y = p.y - eye.y, z = p.z - eye.z;
                return V3{x * right.x + y * right.y + z * right.z, x * up.x + y * up.y + z * up.z,
                          x * fwd.x + y * fwd.y + z * fwd.z};
            };
            constexpr float kNear = 0.5f;
            for (int i = 0; i < g_volumeCount; ++i) {
                const Volume& z = g_volumes[i];
                Shape& s = out[shapes++];
                s.selected = z.selected; s.intake = z.intake; s.segs = 0; s.points = 0;
                auto corner = [&](int ring, int k) {
                    const float along = z.from + (z.to - z.from) * ring / (float)kRings;
                    const float w = z.base + along * 0.25f, angle = 6.2831853f * k / kSides;
                    const float side = std::cos(angle) * w, high = std::sin(angle) * w;
                    return view({z.o.x + z.axis.x * along + z.side.x * side + z.up.x * high,
                                 z.o.y + z.axis.y * along + z.side.y * side + z.up.y * high,
                                 z.o.z + z.axis.z * along + z.side.z * side + z.up.z * high});
                };
                auto edge = [&](V3 a, V3 b) {
                    if (a.z < kNear && b.z < kNear) return;
                    if (a.z < kNear || b.z < kNear) {            // cut at the camera
                        const float k = (kNear - a.z) / (b.z - a.z);
                        const V3 m{a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k, kNear};
                        (a.z < kNear ? a : b) = m;
                    }
                    const Seg g{a.x / (a.z * t), a.y / (a.z * t), b.x / (b.z * t), b.y / (b.z * t)};
                    s.seg[s.segs++] = g;
                    s.point[s.points++] = {g.u1, g.v1};
                    s.point[s.points++] = {g.u2, g.v2};
                };
                for (int ring = 0; ring <= kRings; ++ring)
                    for (int k = 0; k < kSides; ++k) edge(corner(ring, k), corner(ring, (k + 1) % kSides));
                for (int line = 0; line < 8; ++line) edge(corner(0, line * kSides / 8), corner(kRings, line * kSides / 8));
            }
        }
    }
    std::lock_guard<std::mutex> lock(g_shapeLock);
    for (int i = 0; i < shapes; ++i) g_shapes[i] = out[i];
    g_shapeCount = shapes;
}

// Fills the outline around all the points of a shape (its silhouette), line by line.
void Fill(const vise_draw_api_v1* d, const Shape& s, float r, float g, float b) {
    static P2 pts[2 * ((kRings + 1) * kSides + 8)], hull[2 * 2 * ((kRings + 1) * kSides + 8)];
    const int n = s.points;
    if (n < 3) return;
    const float cx = d->viewport_width * 0.5f, cy = d->viewport_height * 0.5f;
    for (int i = 0; i < n; ++i) pts[i] = {cx + s.point[i].x * cy, cy - s.point[i].y * cy};
    std::sort(pts, pts + n, [](const P2& a, const P2& c) { return a.x < c.x || (a.x == c.x && a.y < c.y); });
    auto turn = [](const P2& o, const P2& a, const P2& c) { return (a.x - o.x) * (c.y - o.y) - (a.y - o.y) * (c.x - o.x); };
    int m = 0;
    for (int i = 0; i < n; ++i) { while (m >= 2 && turn(hull[m - 2], hull[m - 1], pts[i]) <= 0.f) --m; hull[m++] = pts[i]; }
    for (int i = n - 2, low = m + 1; i >= 0; --i) { while (m >= low && turn(hull[m - 2], hull[m - 1], pts[i]) <= 0.f) --m; hull[m++] = pts[i]; }
    constexpr float kStep = 3.f;
    for (float y = 0.f; y < d->viewport_height; y += kStep) {
        const float mid = y + kStep * 0.5f;
        float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i + 1 < m; ++i) {
            const P2 a = hull[i], e = hull[i + 1];
            if ((a.y <= mid) == (e.y <= mid)) continue;
            const float x = a.x + (e.x - a.x) * (mid - a.y) / (e.y - a.y);
            if (x < lo) lo = x;
            if (x > hi) hi = x;
        }
        if (lo < 0.f) lo = 0.f;
        if (hi > d->viewport_width) hi = d->viewport_width;
        if (hi > lo) d->draw_rect(d->ctx, lo, y, hi - lo, kStep, r, g, b, 0.18f, 0.f);
    }
}

// Overlay thread: no game natives here.
void VISE_CALL Hud(void*, const vise_draw_api_v1* d) {
    if (!d || !d->draw_rect || !d->draw_line) return;
    if (g_edit && d->draw_text) {
        const char* lines[3] = {
            g_editIntake ? "JetBlast - SUCTION cones    (* = switch to blast)" : "JetBlast - BLAST cones    (* = switch to suction)",
            "4/6 left/right  8/2 nose/tail  9/3 up/down  +/- size  PageUp/Down range",
            "7 next cone   5 add   1 mirror   0 delete   . built-in      (saved as you go)"};
        for (int i = 0; i < 3; ++i) {
            const vise_str_view_t text{lines[i], strlen(lines[i])};
            d->draw_rect(d->ctx, 20.f, 118.f + i * 26.f, 640.f, 26.f, 0.f, 0.f, 0.f, 0.6f, 0.f);
            d->draw_text(d->ctx, 28.f, 122.f + i * 26.f, text, 1.f, 1.f, 1.f, 1.f, 1.f, 0);
        }
    }
    std::lock_guard<std::mutex> lock(g_shapeLock);
    const float cx = d->viewport_width * 0.5f, cy = d->viewport_height * 0.5f;
    for (int i = 0; i < g_shapeCount; ++i) {
        const Shape& s = g_shapes[i];
        const float r = s.selected ? 0.1f : s.intake ? 0.2f : 1.f, g = s.selected ? 1.f : 0.55f,
                    b = s.selected ? 0.2f : s.intake ? 1.f : 0.f;
        Fill(d, s, r, g, b);
        for (int k = 0; k < s.segs; ++k) {
            const Seg& e = s.seg[k];
            d->draw_line(d->ctx, cx + e.u1 * cy, cy - e.v1 * cy, cx + e.u2 * cy, cy - e.v2 * cy, r, g, b, 0.45f, 1.5f);
        }
    }
}

// Editor keys, read every frame. A held key repeats.
bool Pressed(int key) {
    static ULONGLONG next[256] = {};
    const ULONGLONG t = GetTickCount64();
    if (!(GetAsyncKeyState(key) & 0x8000)) { next[key] = 0; return false; }
    if (!next[key]) { next[key] = t + 350; return true; }
    if (t < next[key]) return false;
    next[key] = t + 80;
    return true;
}

void EditKeys() {
    if (!g_edit || !g_editModel) return;
    Layout& l = LayoutOf(g_editModel);
    if (Pressed(VK_MULTIPLY)) { g_editIntake = !g_editIntake; g_selected = 0; }
    Cone* set = g_editIntake ? l.s : l.c;
    int& n = g_editIntake ? l.ns : l.n;
    auto start = [&] {                                           // a set is never left empty
        if (!n) set[n++] = {0.f, 0.f, 0.f, 1.25f};
    };
    bool changed = false;
    struct Move { int key; float side, height, back, radius; };
    static const Move moves[] = {
        {VK_NUMPAD4, 0.25f, 0, 0, 0}, {VK_NUMPAD6, -0.25f, 0, 0, 0}, {VK_NUMPAD8, 0, 0, -0.25f, 0},
        {VK_NUMPAD2, 0, 0, 0.25f, 0}, {VK_NUMPAD9, 0, 0.25f, 0, 0},  {VK_NUMPAD3, 0, -0.25f, 0, 0},
        {VK_ADD, 0, 0, 0, 0.25f},     {VK_SUBTRACT, 0, 0, 0, -0.25f}};
    for (const Move& m : moves) {
        if (!Pressed(m.key)) continue;
        start();
        if (g_selected >= n) g_selected = 0;
        Cone& c = set[g_selected];
        c.side += m.side; c.height += m.height; c.back += m.back;
        c.radius = c.radius + m.radius < 0.5f ? 0.5f : c.radius + m.radius;
        changed = true;
    }
    for (const int key : {VK_PRIOR, VK_NEXT}) {                  // Page Up / Page Down: length of the cone
        if (!Pressed(key)) continue;
        start();
        if (g_selected >= n) g_selected = 0;
        Cone& c = set[g_selected];
        if (c.range <= 0.f) c.range = g_editIntake ? g_suctionReach : g_range;
        c.range += key == VK_PRIOR ? 2.f : -2.f;
        c.range = c.range < 10.f ? 10.f : c.range > 200.f ? 200.f : c.range;
        changed = true;
    }
    if (Pressed(VK_NUMPAD7)) { start(); g_selected = n ? (g_selected + 1) % n : 0; changed = true; }
    if (Pressed(VK_NUMPAD5)) {                                   // new cone, copied from the selected one
        start();
        if (n < 8) { set[n] = set[g_selected < n ? g_selected : 0]; set[n].back += 2.f; g_selected = n++; changed = true; }
    }
    if (Pressed(VK_NUMPAD1)) {                                   // the same cone on the other wing
        start();
        if (n < 8 && g_selected < n) { set[n] = set[g_selected]; set[n].side = -set[n].side; g_selected = n++; changed = true; }
    }
    if (Pressed(VK_NUMPAD0)) {
        start();
        if (n > 1 && g_selected < n) {                       // the last cone cannot be removed
            for (int i = g_selected; i + 1 < n; ++i) set[i] = set[i + 1];
            --n; g_selected = 0; changed = true;
        }
    }
    if (Pressed(VK_DECIMAL)) { n = 0; SaveLayout(l); g_selected = 0; for (Layout& x : g_layouts) x = Layout{}; return; }   // back to the built-in cones
    if (changed) SaveLayout(l);
}

void Step(float dt) {
    g_volumeCount = 0;
    vise_native_ctx_v1 c;
    if (!Call(N_PLAYER_PED, {}, c)) return;
    const Handle me{c.returns[0], c.returns[1]};
    if (!me.valid()) return;
    if (!Call(N_VEH_USING, {me.lo, me.hi, 0}, c)) return;
    const Handle mine{c.returns[0], c.returns[1]};
    const bool driving = Yes(N_IN_VEHICLE, me) && mine.valid();

    const int cars = List(N_NEAR_VEH, me, false, g_cars);
    g_planeCount = 0;
    if (driving) AddPlane(mine);
    for (int i = 0; i < cars && !g_broken; ++i) if (!(driving && g_cars[i] == mine)) AddPlane(g_cars[i]);
    if (!g_planeCount) { g_editModel = 0; return; }
    if (g_edit) {
        V3 at;
        float best = 1e12f;
        g_editModel = 0; g_editPlane = Handle{};
        if (ReadV3(N_COORDS, {me.lo, me.hi, 0}, at))
            for (int i = 0; i < g_planeCount; ++i) {
                const float dx = g_planePos[i].x - at.x, dy = g_planePos[i].y - at.y;
                if (dx * dx + dy * dy < best) { best = dx * dx + dy * dy; g_editModel = g_planeModel[i]; g_editPlane = g_planes[i]; }
            }
    }
    BuildZones();
    if (g_edit) return;                                          // nothing is pushed while editing

    int pushed = 0;
    V3 a;
    for (int i = 0; i < cars && !g_broken; ++i) {
        if (driving && g_cars[i] == mine) continue;
        if (Blast(g_cars[i], a)) { Push(g_cars[i], a, dt); Turn(g_cars[i], 0.9f, 2.2f, 0.6f, dt); ++pushed; }
    }
    if (g_peds) {
        const int n = List(N_NEAR_PED, me, true, g_walkers);
        for (int i = 0; i < n && !g_broken; ++i) {
            if (g_walkers[i] == me || Yes(N_IN_VEHICLE, g_walkers[i])) continue;
            if (Blast(g_walkers[i], a) && KnockDown(g_walkers[i])) { Fly(g_walkers[i], a, dt); Turn(g_walkers[i], 0.3f, 0.3f, 0.4f, dt); ++pushed; }
        }
    }
    if (g_objects) {
        static ULONGLONG nextLook = 0;
        V3 at;
        if (GetTickCount64() >= nextLook && ReadV3(N_COORDS, {me.lo, me.hi, 0}, at)) {
            nextLook = GetTickCount64() + 200;
            FindObjects(!driving, at.z);
        }
        for (int i = 0; i < g_thingCount && !g_broken; ++i) {
            if (!Yes(N_EXISTS, g_things[i])) continue;
            if (!Blast(g_things[i], a)) continue;               // gone, or out of the blast
            WakeOnce(g_things[i], a);
            Push(g_things[i], a, dt);
            Turn(g_things[i], 0.5f, 0.5f, 0.3f, dt);
            ++pushed;
        }
    } else {
        g_thingCount = 0;
    }
    if (g_player) {
        const Handle& self = driving ? mine : me;
        if (Blast(self, a)) {
            if (driving) { Push(mine, a, dt); Turn(mine, 0.9f, 2.2f, 0.6f, dt); }
            else if (KnockDown(me)) { Fly(me, a, dt); Turn(me, 0.3f, 0.3f, 0.4f, dt); }
            ++pushed;
        }
    }
    static ULONGLONG nextLog = 0;
    if (GetTickCount64() >= nextLog) {
        nextLog = GetTickCount64() + 5000;
        char buf[128]; sprintf_s(buf, "JetBlast: %d jet source(s), %d thing(s) pushed", g_planeCount, pushed); Log(buf);
    }
}

void VISE_CALL Script(void*) {
    FindIni();
    ULONGLONG last = GetTickCount64();
    ReadIni();                                                   // once, at startup
    while (g_running.load()) {
        g_host->script_wait(g_host->ctx, 0);
        const ULONGLONG t = GetTickCount64();
        EditKeys();
        Project();                                               // every frame, so the dots follow the camera
        if (t - last < kTickMs) continue;
        const float dt = t - last > 200 ? 0.2f : (float)(t - last) / 1000.f;
        last = t;
        if ((g_power > 1.f || g_suction > 0.f || g_showZone || g_edit) && !g_broken) { Step(dt); Coast(dt); }
        else g_volumeCount = 0;
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (!vise_host_compatible(host) || !info) return VISE_ERR_ABI_MISMATCH;
    g_host = host;
    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR; info->abi_minor = VISE_ABI_MINOR;
    static const char kName[] = "JetBlast", kVer[] = "Beta 2", kAuthor[] = "Kainey";
    info->name = {kName, sizeof(kName) - 1}; info->version = {kVer, sizeof(kVer) - 1}; info->author = {kAuthor, sizeof(kAuthor) - 1};
    vise_target_image_info_v1 ti{}; ti.size = sizeof(ti);
    if (host->target_image(host->ctx, &ti) == VISE_OK && ti.build.len &&
        !(ti.build.len == 7 && memcmp(ti.build.data, "1.0.2.1", 7) == 0)) {
        Log("JetBlast: game build is not 1.0.2.1; not starting");
        return VISE_ERR_NOT_SUPPORTED;
    }
    if (host->register_script(host->ctx, Script, nullptr, &g_script) != VISE_OK) return VISE_ERR_UNAVAILABLE;
    if (!host->register_hud || host->register_hud(host->ctx, Hud, nullptr, &g_hud) != VISE_OK)
        Log("JetBlast: no overlay, the zones cannot be shown");
    Log("JetBlast 0.1.0 by Kainey loaded");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    g_running = false;
    if (host && host->unregister_hud && vise_handle_valid(g_hud)) host->unregister_hud(host->ctx, g_hud);
    if (host && vise_handle_valid(g_script)) host->unregister_script(host->ctx, g_script);
    g_host = nullptr;
}
