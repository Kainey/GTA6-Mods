// RelativeSpeedCrumple.asi by Kainey - based on RealisticDamage by LoronsoDev (MIT License).
// Test edit: comment only, no change in behaviour.
// Modifications Copyright (c) 2026 Kainey.
//
// CREDITS: RelativeSpeedCrumple is based on the mod RealisticDamage by LoronsoDev. The original
// work is his; see the LICENSE and CREDITS.md files.
// Added by Kainey: damage that grows with the impact speed (relative speed between cars, walls),
// occupant injuries, engine effects, crash log and RelativeSpeedCrumple.ini.
//
// The header of the original mod follows.
//
// RealisticDamage.asi - a VISE plugin for GTA VI 1.0.2.1: cars crumple and break like real ones.
// Copyright (c) 2026 LoronsoDev - MIT License (see LICENSE)
//
// The player's car and every car around the player get:
//   - more body deformation: the game's per-car "deformation scale" works as a body stiffness
//     (measured with repeatable 100 km/h roof drops: x0.3 -> ~2.5x the dents, x0.1 -> ~3.8x,
//     each step adding less past x4), so each car's own value is lowered as the multiplier rises (scale: see StiffnessFor),
//   - parts that can break off (bumpers, doors, bonnet),
//   - wheels that can bend and break off on heavy hits,
//   - damaged engines that keep failing: under the game's damage warning an engine wears down
//     while it runs, hangs on for a last gasp, then dies the game's way (stopped, no fire, and it
//     will not start again until the car is repaired).
// Mission cars are left alone unless IncludeMissionVehicles=1 (the car the player drives is
// always included). Settings in plugins\RealisticDamage\RealisticDamage.ini and in VISE Menu.
//
// Native signatures were read from the 1.0.2.1 handlers (entity handles are 16 bytes = two
// argument slots):
//   PED::GET_PED_NEARBY_VEHICLES(handle16 ped, ScriptArray** out): the game allocates a script
//     array of vehicle handles and stores its address in *out. Array: +0x08 u32 count, +0x0C u32
//     capacity, +0x10 u32 element size (16), +0x14 flags, +0x28 data.
//   VEHICLE::_SET_VEHICLE_DEFORMATION_SCALE(handle16, float): writes +0x284 of the vehicle's
//     damage block (+0x278, 0x24 bytes) and has the game recompute when the value changes.
//     Lower = softer body.
//   VEHICLE::_ENABLE_VEHICLE_PART_BREAKING(handle16, i32), SET_VEHICLE_WHEELS_CAN_BREAK(handle16,
//     bool), SET_VEHICLE_CAN_DEFORM_WHEELS(handle16, bool), ENTITY::IS_ENTITY_A_MISSION_ENTITY
//     (handle16) -> bool, ENTITY::DOES_ENTITY_EXIST(handle16) -> bool.
//   VEHICLE::GET_VEHICLE_ENGINE_HEALTH(handle16): 0..1 (1 = undamaged; the game keeps it as
//     1 - damage of the engine part 0xC647B0E0). Its setter is not used: on a damaged engine it
//     wrecks it in one call. VEHICLE::_SET_VEHICLE_PART_GROUP_DAMAGE(handle16, u32 group,
//     float amount, bool relative-to-max, bool add-to-current, handle16 culprit, i32 type) adds
//     damage instead (the same internal call). GET_IS_VEHICLE_ENGINE_RUNNING(handle16) -> bool,
//     ENTITY::GET_ENTITY_SPEED(handle16) -> float m/s.
// To multiply a car's own scale it is read first, through the same two lookups the setter uses
// (handle -> entity, entity+0x9C -> vehicle damage object). Their code bytes are checked before
// the first call; if they differ, each car's own scale is taken as 1.0.

#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>
#include "vise.h"
#include "vise_menu_ext.h"

namespace {

// ---------------------------------------------------------------- settings --
constexpr int kPollMs     = 500;            // the cars around are listed and sorted twice a second
constexpr int kMaxCars    = 256;
constexpr int kForgetPolls = 40;           // ~20 s without being near: forget the car
float g_multMine       = 2.0f;              // settings: YourCarDeformation
float g_multOthers     = 3.0f;              // settings: OtherCarsDeformation
bool  g_partsBreak     = false;             // settings: PartsBreakOff
bool  g_wheelsBreak    = true;             // settings: WheelsCanBreak
bool  g_includeMission = false;            // settings: IncludeMissionVehicles
bool  g_engineFails    = true;             // settings: EngineKeepsFailing
float g_engineBelow    = 0.75f;            // settings: EngineFailsBelowPercent / 100 (where the game warns)
float g_engineMinutes  = 20.f;              // settings: EngineDiesAfterMinutes
float g_wearIdle       = 0.2f;             // settings: EngineWearIdle
float g_wearAt100      = 0.2f;             // settings: EngineWearExtraAt100Kmh
float g_lastGasp       = 10.f;             // settings: EngineLastGaspSeconds
bool  EngineFeatures() { return g_engineFails; }

struct Native { const char* name; uint64_t hash; };
Native N_PLAYER_PED  {"PLAYER::PLAYER_PED_ID",                      0x6471F11FF69D8A77ull};
Native N_VEH_USING   {"PED::GET_VEHICLE_PED_IS_USING",              0xE5D157829F6B52FEull};
Native N_NEARBY      {"PED::GET_PED_NEARBY_VEHICLES",               0x05DEF27D30079634ull};
Native N_EXISTS      {"ENTITY::DOES_ENTITY_EXIST",                  0xD1F0E9882BD42914ull};
Native N_MISSION     {"ENTITY::IS_ENTITY_A_MISSION_ENTITY",         0xB24B442EEC7E6F09ull};
Native N_DEFORM      {"VEHICLE::_SET_VEHICLE_DEFORMATION_SCALE",    0x900563B76B45FEF7ull};
Native N_PARTS       {"VEHICLE::_ENABLE_VEHICLE_PART_BREAKING",     0x017A5FD5D6677F0Cull};
Native N_WHEELS      {"VEHICLE::SET_VEHICLE_WHEELS_CAN_BREAK",      0xFD8A04887C6EC83Bull};
Native N_WHEEL_DEF   {"VEHICLE::SET_VEHICLE_CAN_DEFORM_WHEELS",     0x62DC67671EB57C32ull};
Native N_ENG_GET     {"VEHICLE::GET_VEHICLE_ENGINE_HEALTH",         0xBC4DDF7E6F240053ull};
Native N_ENG_RUN     {"VEHICLE::GET_IS_VEHICLE_ENGINE_RUNNING",     0xD33613CFE552CF8Aull};
Native N_SPEED       {"ENTITY::GET_ENTITY_SPEED",                   0x5ACC207E04945AEFull};
Native N_PART_DMG    {"VEHICLE::_SET_VEHICLE_PART_GROUP_DAMAGE",    0xAE3C5DD8D5A27CA5ull};
Native* kAll[] = {&N_PART_DMG, &N_ENG_GET, &N_ENG_RUN, &N_SPEED, &N_PLAYER_PED, &N_VEH_USING, &N_NEARBY, &N_EXISTS, &N_MISSION,
                  &N_DEFORM, &N_PARTS, &N_WHEELS, &N_WHEEL_DEF};

const vise_host_api_v1* g_host = nullptr;
vise_handle_t g_script{};
vise_handle_t g_hud{};
std::atomic<bool> g_enabled{true};
std::atomic<bool> g_running{true};
bool g_broken = false;
uintptr_t g_base = 0;

void Log(vise_log_level_t lvl, const char* fmt, ...) {
    if (!g_host) return;
    char buf[512];
    va_list ap; va_start(ap, fmt);
    int n = _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)strlen(buf);
    g_host->log(g_host->ctx, lvl, vise_str_view_t{buf, (size_t)n});
}
void Break(const char* why) {
    if (!g_broken) { g_broken = true; Log(VISE_LOG_WARN, "RelativeSpeedCrumple: turned off: %s", why); }
}

// ----------------------------------------------------------------- natives --
struct Handle {
    uint64_t lo = 0, hi = 0;
    bool valid() const { return lo || hi; }
    bool operator==(const Handle& o) const { return lo == o.lo && hi == o.hi; }
};

bool Call(const Native& n, std::initializer_list<uint64_t> args, vise_native_ctx_v1& c) {
    if (g_broken) return false;
    memset(&c, 0, sizeof(c));
    c.size = sizeof(c);
    c.arg_count = (uint32_t)args.size();
    uint32_t i = 0;
    for (uint64_t a : args) c.args[i++] = a;
    vise_status_t st = g_host->invoke_native(g_host->ctx, n.hash, &c);
    if (st != VISE_OK) { Log(VISE_LOG_WARN, "RelativeSpeedCrumple: %s -> %s", n.name, vise_status_name(st)); Break("a native call failed"); return false; }
    return true;
}
uint64_t AsF(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
float RFloat(const vise_native_ctx_v1& c) { float f; memcpy(&f, c.returns, 4); return f; }
bool Bool(const Native& n, const Handle& h) { vise_native_ctx_v1 c; return Call(n, {h.lo, h.hi}, c) && (c.returns[0] & 0xFF); }

// ------------------------------------------------------- nearby car array --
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

// --------------------------------------------------- a car's own scale --
// handle -> entity (0xD35050, takes a pointer to the 16-byte handle); entity+0x9C -> vehicle
// damage object (0x4DB7A10); its float at +0x284 is the deformation scale.
constexpr uintptr_t kRvaEntity = 0xD35050, kRvaDamageObj = 0x4DB7A10, kRvaSetter = 0x5E8B790;
const uint8_t kSigEntity[16]    = {0x56,0x48,0x83,0xEC,0x20,0xE8,0x76,0x22,0x70,0xFF,0x48,0x85,0xC0,0x74,0x1E,0x48};
const uint8_t kSigDamageObj[16] = {0x89,0xC8,0x25,0x00,0x00,0x3E,0x00,0x3D,0x00,0x00,0x04,0x00,0x75,0x33,0x81,0xE1};
const uint8_t kSigSetter[16]    = {0x48,0x83,0xEC,0x68,0xC5,0xF8,0x29,0x74,0x24,0x50,0x48,0x8B,0x01,0x48,0x8B,0x49};
constexpr uintptr_t kEntityIdOff = 0x9C, kScaleOff = 0x284;
using EntityFn = void* (__fastcall*)(const void* handle16);
using DamageObjFn = void* (__fastcall*)(uint32_t id);
EntityFn g_entityFn = nullptr;
DamageObjFn g_damageObjFn = nullptr;

bool Matches(uintptr_t a, const uint8_t* sig, size_t n) { uint8_t b[16]; return ReadBlock(a, b, n) && memcmp(b, sig, n) == 0; }

uintptr_t FindLarpImage() {
    HMODULE mods[1024]; DWORD need = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &need)) return 0;
    DWORD n = need / sizeof(HMODULE); if (n > 1024) n = 1024;
    for (DWORD i = 0; i < n; i++) {
        wchar_t name[MAX_PATH];
        if (GetModuleBaseNameW(GetCurrentProcess(), mods[i], name, MAX_PATH) &&
            _wcsnicmp(name, L"larp-image-", 11) == 0) return (uintptr_t)mods[i];
    }
    return 0;
}

void InitScaleReader() {
    g_base = FindLarpImage();
    if (!g_base) { Log(VISE_LOG_WARN, "RelativeSpeedCrumple: game image not found; each car's own scale taken as 1.0"); return; }
    if (Matches(g_base + kRvaEntity, kSigEntity, 16) && Matches(g_base + kRvaDamageObj, kSigDamageObj, 16) &&
        Matches(g_base + kRvaSetter, kSigSetter, 16)) {
        g_entityFn = (EntityFn)(g_base + kRvaEntity);
        g_damageObjFn = (DamageObjFn)(g_base + kRvaDamageObj);
    } else {
        Log(VISE_LOG_WARN, "RelativeSpeedCrumple: game code differs from 1.0.2.1; each car's own scale taken as 1.0");
    }
}

bool ReadScaleRaw(const Handle* h, float* out) {
    __try {
        void* ent = g_entityFn(h);
        if (!ent) return false;
        uint32_t id = *(volatile uint32_t*)((uintptr_t)ent + kEntityIdOff);
        void* obj = g_damageObjFn(id);
        if (!obj) return false;
        *out = *(volatile float*)((uintptr_t)obj + kScaleOff);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// The car's current deformation scale; 1.0 when it cannot be read.
float ReadScale(const Handle& h, bool& known) {
    known = false;
    if (!g_entityFn) return 1.f;
    alignas(16) Handle copy = h;
    float v = 0;
    if (!ReadScaleRaw(&copy, &v) || !std::isfinite(v) || v <= 0.f || v > 100.f) return 1.f;
    known = true;
    return v;
}

// ------------------------------------------------------------------ cars --
struct Car {
    Handle h;
    float own = 1.f;        // the car's own scale, before us
    float applied = -1.f;   // what we last set
    bool skip = false;      // a mission car we leave alone
    bool mission = false;   // belongs to a mission (when first seen)
    bool mine = false;      // the car the player is in right now
    float engTarget = -1.f; // failing engine: where its health should be by now (-1 = not failing)
    float engPending = 0.f; // failing engine: damage owed but not yet sent
    float gaspLeft = -1.f;  // at the bottom: seconds of running left before it dies (-1 = not there yet)
    bool partsDone = false, wheelsDone = false;
    int lastSeen = 0;
    bool used = false;
    bool close = false;     // among the closest cars at the last list refresh
    float peakSpeed = 0.f;
    float vx = 0.f, vy = 0.f, vz = 0.f;   // velocity on the previous pass
    bool hasV = false;
    float logWait = 0.f;    // only one log line per crash
    float koWait = 0.f;     // avoids triggering again during the same crash
    float hold = 0.f;       // seconds during which the impact speed is held
};
Car g_cars[kMaxCars];
int g_poll = 0;

Car* Find(const Handle& h) { for (Car& c : g_cars) if (c.used && c.h == h) return &c; return nullptr; }
Car* Slot() {
    Car* oldest = &g_cars[0];
    for (Car& c : g_cars) { if (!c.used) return &c; if (c.lastSeen < oldest->lastSeen) oldest = &c; }
    return oldest;
}

// The stiffness that gives about `mult` times the base game's dents (see the top of the file).
constexpr float kStiffnessExp = 1.35f;
// "Linear" scale: the targeted dents grow steadily with the multiplier (1 -> x1, 20 -> about x5),
// and the body stiffness is then worked back from the original author's measurements
// (dents x2.5 at 0.3, x3.8 at 0.1; beyond that it is an estimate).
//
// NOTE - damage scale (impact speed -> result):
//   speed      multiplier   targeted dents   stiffness (share of the car's original value)
//     0 km/h     x1             x1.00            1.00
//    25 km/h     x2             x1.21            0.84
//    50 km/h     x3             x1.42            0.71
//    75 km/h     x6.5           x2.16            0.39
//   100 km/h     x10            x2.89            0.21
//   150 km/h     x13            x3.53            0.13
//   200 km/h     x15            x3.95            0.081
//   250 km/h     x20            x5.00            0.018
// Straight lines between the points of SpeedMult.
// "Targeted dents" is a goal, not an in-game measurement. With PlayerAdvantage=1 the multiplier of
// your own car is halved.
float StiffnessFor(float own, float mult) {
    if (mult <= 1.f) return own / std::pow(mult, kStiffnessExp);   // player advantage at low speed
    float dents = 1.f + 4.f * (mult - 1.f) / 19.f;
    float logRatio;
    if (dents <= 2.5f)      logRatio = -1.204f * (dents - 1.f) / 1.5f;
    else if (dents <= 3.8f) logRatio = -1.204f - 1.099f * (dents - 2.5f) / 1.3f;
    else                    logRatio = -2.303f - 1.741f * (dents - 3.8f) / 1.2f;
    return own * std::exp(logRatio);
}

void SetScale(Car& car, float v) {
    vise_native_ctx_v1 c;
    if (Call(N_DEFORM, {car.h.lo, car.h.hi, AsF(v)}, c)) car.applied = v;
}

// Before forgetting a car, give it its own value back, otherwise it would be read already softened
// the next time and softened again.
void Forget(Car& car) {
    if (car.used && !car.skip && !g_broken && car.applied >= 0.f && Bool(N_EXISTS, car.h)) SetScale(car, car.own);
    car = Car{};
}

// Puts every car we changed back the way the game had it (mod switched off or unloaded).
void RestoreAll() {
    for (Car& car : g_cars) {
        if (!car.used) continue;
        if (!car.skip && !g_broken && Bool(N_EXISTS, car.h)) {
            if (car.applied >= 0.f) SetScale(car, car.own);
        }
        car = Car{};
    }
}

// Damaged engines: the game never wears an engine down by itself (it only loses health in hits),
// but at 0 it kills it: the engine stops, cannot be started until the car is repaired, and the
// player gets the game's notice. The mod wears an engine that is under the game's damage warning
// (70%) down to 0 while it runs, so it ends the game's way.

// One step of a failing engine: below `below` (0..1) it loses below/minutes per minute times
// idle + at100 * (speed / 100 km/h). Never raises health, never goes under 0.
float EngineStep(float health, float below, float minutes, float idle, float at100, float speedMs, float dtSec) {
    if (health <= 0.f || health >= below || minutes <= 0.f) return health;
    float perSec = below / (minutes * 60.f);
    float factor = speedMs >= 27.8f ? 2.f : 1.f;   // 20 min below 100 km/h, 10 min from 100 up
    float next = health - perSec * factor * dtSec;
    return next < 0.f ? 0.f : next;
}

constexpr uint64_t kEnginePart = 0xC647B0E0;   // the engine part group (the game's own engine-health natives use it)
//   _SET_VEHICLE_PART_GROUP_DAMAGE(veh, group, amount, relative-to-max, add-to-current, culprit handle16, damage type):
//   the same internal call as SET_VEHICLE_ENGINE_HEALTH, which uses "set to" (add-to-current = 0).
void AddEngineDamage(Car& car, float amount) {
    vise_native_ctx_v1 c;
    Call(N_PART_DMG, {car.h.lo, car.h.hi, kEnginePart, AsF(amount), 1, 1, 0, 0, 0}, c);
}
// The end: every engine part at exactly its full damage, like a crash that kills it. Going past
// the maximum (adding a little more "to be sure") is what sets an engine on fire.
void KillEngine(Car& car) {
    vise_native_ctx_v1 c;
    Call(N_PART_DMG, {car.h.lo, car.h.hi, kEnginePart, AsF(1.f), 1, 0, 0, 0, 0}, c);
}

// The failing follows a target of its own, lowered at a steady pace, and exactly what the target
// drops is sent as added engine damage (never derived from the game's reading, which lags).
void EngineWear(Car& car, float writeStep, float dtSec) {
    vise_native_ctx_v1 c;
    if (!g_engineFails) { car.engTarget = -1.f; car.engPending = 0.f; return; }
    if (!Call(N_ENG_GET, {car.h.lo, car.h.hi}, c)) return;
    float health = RFloat(c);
    if (!std::isfinite(health)) return;
    if (health >= g_engineBelow || health <= 0.f) { car.engTarget = -1.f; car.engPending = 0.f; car.gaspLeft = -1.f; return; }   // fine, repaired or dead
    if (car.engTarget < 0.f) car.engTarget = health;                     // starts failing
    else if (health < car.engTarget - 0.02f) { car.engTarget = health; car.engPending = 0.f; }   // hit again: carry on from there
    bool running = Call(N_ENG_RUN, {car.h.lo, car.h.hi}, c) && (c.returns[0] & 0xFF);
    float speed = 0.f;
    if (running && Call(N_SPEED, {car.h.lo, car.h.hi}, c)) { speed = RFloat(c); if (!std::isfinite(speed)) speed = 0.f; }
    if (running) {
        float next = EngineStep(car.engTarget, g_engineBelow, g_engineMinutes, g_wearIdle, g_wearAt100, speed, dtSec);
        car.engPending += car.engTarget - next;
        car.engTarget = next;
    }
    if (car.engTarget <= 0.f) {                                          // the bottom: a last gasp, then the game kills it
        if (car.engPending > 0.f) {                                      // down to the last bit first
            float add = car.engPending; if (add > health - 0.01f) add = health - 0.01f;
            if (add > 0.f) AddEngineDamage(car, add);
            car.engPending = 0.f;
        }
        if (car.gaspLeft < 0.f) car.gaspLeft = g_lastGasp;
        if (running) car.gaspLeft -= dtSec;
        if (car.gaspLeft <= 0.f) KillEngine(car);
    } else if (car.engPending >= writeStep) {
        if (car.engPending > health - 0.01f) car.engPending = health - 0.01f;   // the last bit is KillEngine's
        if (car.engPending > 0.f) AddEngineDamage(car, car.engPending);
        car.engPending = 0.f;
    }
}

// Kainey's curve, tuned in game with CrumpleDebug: straight lines between these points.
// Nothing was tested under 50 km/h yet: 0 km/h = x1 is a provisional start.
struct CurvePoint { float kmh, mult; };
constexpr CurvePoint kCurve[] = {{0.f, 1.f}, {50.f, 3.f}, {100.f, 10.f}, {150.f, 13.f}, {200.f, 15.f}, {250.f, 20.f}};
float SpeedMult(float speedMs) {
    float kmh = speedMs * 3.6f;
    if (!(kmh > kCurve[0].kmh)) return kCurve[0].mult;
    for (size_t i = 1; i < sizeof(kCurve) / sizeof(kCurve[0]); i++) {
        const CurvePoint &a = kCurve[i - 1], &b = kCurve[i];
        if (kmh <= b.kmh) return a.mult + (b.mult - a.mult) * (kmh - a.kmh) / (b.kmh - a.kmh);
    }
    return kCurve[sizeof(kCurve) / sizeof(kCurve[0]) - 1].mult;      // x20 from 250 km/h
}

// Player advantage: the curve's result is halved for the player's car.
bool g_advantage = false;  bool g_killPassengers = false;  bool g_killOthers = true;
bool g_crashKillsEngine = false;   // a crash above 150 km/h (impact speed) kills the engine
bool g_crashKillsMissionEngine = false;   // same, on mission vehicles (independent of the deformation option)
float FinalMult(float speedMs, bool mine) { return SpeedMult(speedMs) * (mine && g_advantage ? 0.5f : 1.f); }

void Apply(Car& car) {
    vise_native_ctx_v1 c;
    bool known = false;
    float cur = ReadScale(car.h, known);
    if (car.applied < 0.f) car.own = cur;                                   // first time
    else if (known && std::fabs(cur - car.applied) > 1e-4f) car.own = cur;  // something else changed it since
    float mult = FinalMult(car.peakSpeed, car.mine);
    float want = StiffnessFor(car.own, mult);
    if (car.applied < 0.f || std::fabs(want - car.applied) > 1e-4f || (known && std::fabs(cur - want) > 1e-4f)) SetScale(car, want);
    if (g_partsBreak && !car.partsDone && Call(N_PARTS, {car.h.lo, car.h.hi, 1}, c)) car.partsDone = true;
    if (g_wheelsBreak && !car.wheelsDone &&
        Call(N_WHEELS, {car.h.lo, car.h.hi, 1}, c) && Call(N_WHEEL_DEF, {car.h.lo, car.h.hi, 1}, c)) car.wheelsDone = true;
    // the player's car is worn every frame (see Script) so its gauge falls smoothly
    if (EngineFeatures() && !car.mine) EngineWear(car, 0.005f, kPollMs / 1000.f);
}

#include "CrashTestKeys.h"

void Visit(const Handle& h, bool isPlayers) {
    if (!h.valid() || g_broken) return;
    Car* car = Find(h);
    if (!car) {
        car = Slot();
        if (car->used && !car->skip && car->applied >= 0.f && Bool(N_EXISTS, car->h)) SetScale(*car, car->own);
        *car = Car{};
        car->used = true; car->h = h;
        car->mission = !isPlayers && Bool(N_MISSION, h);
        car->skip = car->mission && !g_includeMission;
    }
    car->lastSeen = g_poll;
    car->mine = isPlayers;
    if (isPlayers) car->skip = false;
    if (bench::g_target == h) { car->mission = false; car->skip = false; }   // the test car counts as a normal car
    if (!car->skip) Apply(*car);
}

Handle g_mine;            // the car the player is in (from the last Step)
alignas(16) uint64_t g_arrayOut = 0;
Handle g_near[64];

void PickClosest(const Handle& ped);

void Step() {
    g_poll++;
    vise_native_ctx_v1 c;
    if (!Call(N_PLAYER_PED, {}, c)) return;
    Handle ped{c.returns[0], c.returns[1]};
    if (!ped.valid()) return;
    if (!Call(N_VEH_USING, {ped.lo, ped.hi, 0}, c)) return;
    Handle mine{c.returns[0], c.returns[1]};
    g_mine = mine;
    if (mine.valid()) Visit(mine, true);

    g_arrayOut = 0;
    if (!Call(N_NEARBY, {ped.lo, ped.hi, (uint64_t)(uintptr_t)&g_arrayOut}, c)) return;
    int n = ReadHandleArray((uintptr_t)g_arrayOut, g_near, 64);
    if (n < 0) { Break("the nearby-car list has an unknown layout"); return; }
    for (int i = 0; i < n && !g_broken; i++) if (!(g_near[i] == mine)) Visit(g_near[i], false);

    if (bench::g_target.valid() && !(bench::g_target == mine)) {   // the test car is followed from 100 m, not only when near
        Car* t = Find(bench::g_target);
        if (!t || t->lastSeen != g_poll) Visit(bench::g_target, false);
    }

    for (Car& car : g_cars)
        if (car.used && g_poll - car.lastSeen > kForgetPolls) Forget(car);   // far away for a while: original value given back
    PickClosest(ped);
}

// Impact speed for every car within 100 m of the player (on foot or driving).
// If another car is on a collision course, the relative speed between the two counts;
// otherwise (wall, scenery) the car's own speed counts.
Native N_VELOCITY{"ENTITY::GET_ENTITY_VELOCITY", 0x27306B56B7FA2D4Eull};
Native N_COORDS  {"ENTITY::GET_ENTITY_COORDS",   0x6C660BB25792A0F9ull};

struct V3 { float x = 0.f, y = 0.f, z = 0.f; };

bool ReadV3(const Native& n, const Handle& h, uint64_t arg, V3& out) {
    vise_native_ctx_v1 c;
    if (!Call(n, {h.lo, h.hi, arg}, c)) return false;
    memcpy(&out, c.returns, sizeof(out));
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

V3 Sub(const V3& a, const V3& b) { return V3{a.x - b.x, a.y - b.y, a.z - b.z}; }
float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

struct Snap { Car* car; V3 p, v; float d2; };
constexpr int kMaxActive = 20;   // only the 20 closest cars are tracked
Snap g_snap[kMaxCars];

// Once per list refresh: marks the closest cars, the only ones followed until the next refresh.
void PickClosest(const Handle& ped) {
    V3 me;
    if (!ReadV3(N_COORDS, ped, 1, me)) return;
    int n = 0;
    for (Car& car : g_cars) {
        car.close = false;
        V3 p;
        if (!car.used || car.lastSeen != g_poll || !ReadV3(N_COORDS, car.h, 1, p)) continue;
        const V3 d = Sub(p, me);
        g_snap[n].car = &car; g_snap[n].d2 = Dot(d, d); n++;
    }
    std::sort(g_snap, g_snap + n, [](const Snap& a, const Snap& b) {
        return a.car->mine != b.car->mine ? a.car->mine : a.d2 < b.d2;
    });
    for (int i = 0; i < n && i < kMaxActive; i++) g_snap[i].car->close = true;
}

// Occupants are killed by crashes above 100 km/h (random threshold, give or take 5 km/h).
Native N_SEAT      {"VEHICLE::GET_PED_IN_VEHICLE_SEAT", 0x8F49AC9944BF22DDull};
Native N_IS_PLAYER {"PED::IS_PED_A_PLAYER",             0x73934974EDACB3CBull};
Native N_KNOCKOUT  {"PED::_SET_KNOCKED_OUT_STATE",      0x01FA1D628C520E9Dull};

Native N_CAN_INCAP {"PED::SET_PED_CAN_BE_INCAPACITATED", 0x2753BEA2BB08AA07ull};
Native N_INCAP     {"PED::_FORCE_AI_INCAPACITATION",    0xCE9DC6B2D62696E0ull};

Native N_KO_TASK {"TASK::TASK_KNOCKED_OUT", 0xF5B6A5D706FBD80Full};

Native N_KILL {"ENTITY::SET_ENTITY_HEALTH", 0x742054EA53D89812ull};

// true: Jason, Lucia and mission characters are never killed. false: everyone except you.
bool g_spareStory = true;

// Path of a file next to the .asi (in Plugins).
bool PluginFile(const char* name, char (&out)[MAX_PATH]) {
    HMODULE self = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)&PluginFile, &self)) return false;
    char dir[MAX_PATH];
    if (!GetModuleFileNameA(self, dir, MAX_PATH)) return false;
    char* slash = strrchr(dir, '\\'); if (!slash) return false;
    *slash = 0;
    char* hot = strrchr(dir, '\\');                         // VISE loads a copy from .vise-hot
    if (hot && strcmp(hot, "\\.vise-hot") == 0) *hot = 0;
    sprintf_s(out, "%s\\%s", dir, name);
    return true;
}

// Older ini: adds KillOtherCarPassengers just above KillYourPassengers.
void AddKillOthersLine(const char* path) {
    if (GetPrivateProfileIntA("Options", "KillOtherCarPassengers", 7, path) != 7) return;
    static char text[16384], out[17000];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    char* at = strstr(text, "; 1 = the passengers of your car");
    if (!at) at = strstr(text, "KillYourPassengers");
    if (!at || n >= sizeof(text) - 1) { WritePrivateProfileStringA("Options", "KillOtherCarPassengers", "1", path); return; }
    sprintf_s(out, "%.*s; 1 = the people in other cars die in crashes above about 100 km/h of relative speed (0 = they never do)\nKillOtherCarPassengers=1\n%s",
              (int)(at - text), text, at);
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(out, f);
    fclose(f);
}

// Older ini: adds a comment line at the top, unless `marker` is already in the file.
void AddTopLine(const char* path, const char* marker, const char* line) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1 || strstr(text, marker)) return;
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(line, f);
    fputs("\n", f);
    fputs(text, f);
    fclose(f);
}

// Older ini: adds the headlights remark just above PartsBreakOff.
#define HEADLIGHTS_NOTE "; (0 does not cover the headlights: they can still fall off in a crash)\n"
void AddHeadlightsNote(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1 || strstr(text, "headlights")) return;
    char* at = strstr(text, "\nPartsBreakOff");
    if (!at) return;
    at++;
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fwrite(text, 1, (size_t)(at - text), f);
    fputs(HEADLIGHTS_NOTE, f);
    fputs(at, f);
    fclose(f);
}

// Writes "; default: N" just above each option that does not have it yet (new or older ini).
// Keep these values the same as the ones in LoadOptions.
struct IniDefault { const char* key; int value; };
constexpr IniDefault kIniDefaults[] = {
    {"EngineWearOn", 1}, {"KillOtherCarPassengers", 1}, {"KillYourPassengers", 0}, {"SpareStoryCharacters", 1},
    {"PlayerAdvantage", 0}, {"IncludeMissionVehicles", 0}, {"PartsBreakOff", 0}, {"WheelsCanBreak", 1},
    {"CrashKillsEngine", 0}, {"CrashKillsMissionEngine", 0}, {"CrashLog", 0}, {"CrashDisplay", 0},
    {"CrashTestMode", 0}};
void AddDefaults(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1) return;
    std::string out;
    bool changed = false, noted = false;                    // noted: the line above is a "; default:" one
    for (const char* line = text; *line;) {
        const char* end = strchr(line, '\n');
        const size_t len = end ? (size_t)(end - line) + 1 : strlen(line);
        for (const IniDefault& d : kIniDefaults) {
            const size_t k = strlen(d.key);
            if (noted || strncmp(line, d.key, k) != 0 || (line[k] != '=' && line[k] != ' ')) continue;
            out += "; default: " + std::to_string(d.value) + "\n";
            changed = true;
        }
        noted = strncmp(line, "; default:", 10) == 0;
        out.append(line, len);
        line += len;
    }
    if (!changed || fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(out.c_str(), f);
    fclose(f);
}

// Older ini: moves a key, with its comment lines, above EngineWearOn.
void MoveAboveEngineWear(const char* path, const char* name) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1) return;
    std::string s = text;
    if (!s.empty() && s.back() != '\n') s += '\n';
    // start of the block of a key: its line and the comment lines just above it
    auto start = [&](const char* key) {
        size_t at = s.find(std::string("\n") + key);
        if (at == std::string::npos) return at;
        at++;
        while (at >= 2) {
            const size_t nl = s.rfind('\n', at - 2);
            const size_t prev = nl == std::string::npos ? 0 : nl + 1;
            if (s[prev] != ';') break;
            at = prev;
        }
        return at;
    };
    const size_t from = start(name), to = start("EngineWearOn");
    if (from == std::string::npos || to == std::string::npos || from < to) return;
    const size_t end = s.find('\n', s.find(std::string("\n") + name, from ? from - 1 : 0) + 1) + 1;
    const std::string block = s.substr(from, end - from);
    s.erase(from, end - from);
    s.insert(to, block);
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(s.c_str(), f);
    fclose(f);
}

// Older ini: says that PlayerAdvantage is not tested yet.
void MarkAdvantageUntested(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    const char* old = "damage multiplier halved";
    char* at = strstr(text, old);
    if (n >= sizeof(text) - 1 || !at || strstr(text, "halved (not tested yet)")) return;
    std::string s = text;
    s.insert((size_t)(at - text) + strlen(old), " (not tested yet)");
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(s.c_str(), f);
    fclose(f);
}

// One empty line after each option; an option stays stuck to its description.
void SpaceOptions(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1) return;
    std::string out;
    for (const char* line = text; *line;) {
        const char* end = strchr(line, '\n');
        const size_t len = end ? (size_t)(end - line) : strlen(line);
        if (len) {                                        // old empty lines are dropped
            out.append(line, len);
            out += '\n';
            if (line[0] != ';' && line[0] != '[' && memchr(line, '=', len)) out += '\n';
        }
        line += end ? len + 1 : len;
    }
    if (out == text || fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(out.c_str(), f);
    fclose(f);
}

#define CRASH_TEST_OPTION \
    "; 1 = crash test mode (numpad keys, NumLock on)\n" \
    "; Numpad 1: parked car 100 m ahead, facing the same way as you\n" \
    "; Numpad 2: parked car 100 m ahead, side on (90 degrees)\n" \
    "; Numpad 3: parked car 100 m ahead, facing you\n" \
    "; The spawned car is a new one of the same model as the car you drive\n" \
    "; On foot, it is a Vapid Stanier\n" \
    "; Numpad 0: speed limiter on / off (holds the set speed, 100 km/h to start with)\n" \
    "; Numpad 6: set speed +10 km/h\n" \
    "; Numpad 4: set speed -10 km/h\n" \
    "CrashTestMode=0\n"
// Older ini: CrashTestKeys becomes CrashTestMode (same value), with every key explained.
// Also adds the option when the ini has neither.
void RenameCrashTestOption(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1 || strstr(text, "\nCrashTestMode")) return;
    const bool wasOn = GetPrivateProfileIntA("Debug", "CrashTestKeys", 0, path) != 0;
    std::string out, comments;                           // comments are held until we know whose they are
    for (const char* line = text; *line;) {
        const char* end = strchr(line, '\n');
        const size_t len = end ? (size_t)(end - line) + 1 : strlen(line);
        if (line[0] == ';') comments.append(line, len);
        else if (strncmp(line, "CrashTestKeys", 13) == 0) comments.clear();
        else { out += comments; comments.clear(); out.append(line, len); }
        line += len;
    }
    out += comments;
    if (!out.empty() && out.back() != '\n') out += '\n';
    std::string block = CRASH_TEST_OPTION;
    if (wasOn) block.replace(block.rfind("=0"), 2, "=1");
    out += block;                                        // [Debug] is the last section
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(out.c_str(), f);
    fclose(f);
}

// Older ini: says which car is spawned, just above the speed limiter keys.
void AddSpawnedCarNote(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    const char* at = strstr(text, "; Numpad 0: speed limiter");
    if (n >= sizeof(text) - 1 || !at || strstr(text, "Vapid Stanier")) return;
    std::string s = text;
    s.insert((size_t)(at - text), "; The spawned car is a new one of the same model as the car you drive\n; On foot, it is a Vapid Stanier\n");
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(s.c_str(), f);
    fclose(f);
}

// Older ini: completes a description by adding `add` right after `after`, once.
void CompleteNote(const char* path, const char* after, const char* add) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    const char* at = strstr(text, after);
    if (n >= sizeof(text) - 1 || !at || strstr(text, add)) return;
    std::string s = text;
    s.insert((size_t)(at - text) + strlen(after), add);
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(s.c_str(), f);
    fclose(f);
}

// Settings: RelativeSpeedCrumple.ini (created if missing, read once at startup).
bool g_journal = false;
std::atomic<bool> g_crashDisplay{false};                 // CrashDisplay: the last crashes in a small window in game

// Older ini: adds CrashDisplay just under CrashLog.
#define CRASH_DISPLAY_OPTION "; 1 = show the last crashes in a small window in game\nCrashDisplay=0\n"
void AddCrashDisplayLine(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1 || strstr(text, "CrashDisplay")) return;
    char* at = strstr(text, "\nCrashLog");
    if (!at) return;
    char* end = strchr(at + 1, '\n');
    const size_t head = end ? (size_t)(end + 1 - text) : n;
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fwrite(text, 1, head, f);
    if (!end) fputs("\n", f);
    fputs(CRASH_DISPLAY_OPTION, f);
    fputs(text + head, f);
    fclose(f);
}
void LoadOptions() {
    static char path[MAX_PATH] = "";
    if (!path[0] && !PluginFile("RelativeSpeedCrumple.ini", path)) return;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") == 0 && f) fclose(f);
    else if (fopen_s(&f, path, "w") == 0 && f) {
        fputs("; RelativeSpeedCrumple: 1 = on, 0 = off\n"
              "; RelativeSpeedCrumple is in BETA: expect bugs.\n"
              "; Known issues and limits:\n"
              "; - a car you jump out of while it is moving may not deform\n"
              "; - only the 20 closest cars are handled\n"
              "; - made for game build 1.0.2.1 only\n"
              "; - many options have not been fully tested in game\n"
              "; All crash speeds are RELATIVE speeds: two cars head-on at 50 km/h each count as 100 km/h.\n"
              "[Options]\n"
              "; 0 = mission vehicles are left alone, 1 = the mod affects them too (missions include races)\n"
              "IncludeMissionVehicles=0\n"
              "; 1 = bumpers, doors and bonnet can detach from the car (off by default: it makes crashes look less impressive)\n"
              HEADLIGHTS_NOTE
              "PartsBreakOff=0\n"
              "; 1 = wheels can bend and break off\n"
              "WheelsCanBreak=1\n"
              "; the engine wears down under 75 % health\n"
              "EngineWearOn=1\n"
              "; 1 = the people in other cars die in crashes above about 100 km/h of relative speed (0 = they never do)\n"
              "KillOtherCarPassengers=1\n"
              "; 1 = the passengers of your car can die too\n"
              "KillYourPassengers=0\n"
              "; Jason, Lucia and mission characters do not die (0 = hardcore mode)\n"
              "SpareStoryCharacters=1\n"
              "; your car: damage multiplier halved (not tested yet)\n"
              "PlayerAdvantage=0\n"
              "; 1 = a crash above 150 km/h of relative speed kills the engine (your car and the others)\n"
              "CrashKillsEngine=0\n"
              "; 1 = the engine also breaks on mission vehicles (if CrashKillsEngine=1)\n"
              "CrashKillsMissionEngine=0\n"
              "[Debug]\n"
              "; 1 = write every crash to RelativeSpeedCrumple.log\n"
              "CrashLog=0\n"
              CRASH_DISPLAY_OPTION
              CRASH_TEST_OPTION, f);
        fclose(f);
    }
    AddKillOthersLine(path);
    AddHeadlightsNote(path);
    AddTopLine(path, "RELATIVE speeds", "; All crash speeds are RELATIVE speeds: two cars head-on at 50 km/h each count as 100 km/h.");
    AddTopLine(path, "Known issues", "; Known issues and limits:\n; - a car you jump out of while it is moving may not deform\n; - only the 20 closest cars are handled\n; - made for game build 1.0.2.1 only\n; - many options have not been fully tested in game");
    AddTopLine(path, "BETA", "; RelativeSpeedCrumple is in BETA: expect bugs.");
    g_killOthers = GetPrivateProfileIntA("Options", "KillOtherCarPassengers", 1, path) != 0;
    if (GetPrivateProfileIntA("Options", "PlayerAdvantage", 7, path) == 7)
        WritePrivateProfileStringA("Options", "PlayerAdvantage", "0", path);
    for (const char* key : {"KillYourPassengers", "IncludeMissionVehicles"})      // older ini: add the line
        if (GetPrivateProfileIntA("Options", key, 7, path) == 7)
            WritePrivateProfileStringA("Options", key, "0", path);
    if (GetPrivateProfileIntA("Options", "PartsBreakOff", 7, path) == 7)
        WritePrivateProfileStringA("Options", "PartsBreakOff", "0", path);
    if (GetPrivateProfileIntA("Options", "WheelsCanBreak", 7, path) == 7)
        WritePrivateProfileStringA("Options", "WheelsCanBreak", "1", path);
    g_partsBreak  = GetPrivateProfileIntA("Options", "PartsBreakOff", 0, path) != 0;
    g_wheelsBreak = GetPrivateProfileIntA("Options", "WheelsCanBreak", 1, path) != 0;
    if (GetPrivateProfileIntA("Options", "CrashKillsEngine", 7, path) == 7)
        WritePrivateProfileStringA("Options", "CrashKillsEngine", "0", path);
    g_crashKillsEngine = GetPrivateProfileIntA("Options", "CrashKillsEngine", 0, path) != 0;
    if (GetPrivateProfileIntA("Options", "CrashKillsMissionEngine", 7, path) == 7)
        WritePrivateProfileStringA("Options", "CrashKillsMissionEngine", "0", path);
    g_crashKillsMissionEngine = GetPrivateProfileIntA("Options", "CrashKillsMissionEngine", 0, path) != 0;
    g_includeMission = GetPrivateProfileIntA("Options", "IncludeMissionVehicles", 0, path) != 0;
    if (GetPrivateProfileIntA("Debug", "CrashLog", 7, path) == 7)            // older ini: add the section
        WritePrivateProfileStringA("Debug", "CrashLog", "0", path);
    AddCrashDisplayLine(path);
    g_crashDisplay = GetPrivateProfileIntA("Debug", "CrashDisplay", 0, path) != 0;
    g_journal     = GetPrivateProfileIntA("Debug", "CrashLog", 0, path) != 0;
    RenameCrashTestOption(path);
    AddSpawnedCarNote(path);
    CompleteNote(path, "1 = the mod affects them too", " (missions include races)");
    CompleteNote(path, "can detach from the car", " (off by default: it makes crashes look less impressive)");
    CompleteNote(path, "they can still fall off in a crash)", "\n; (0 does not stop parts from coming off completely: they just come off less in crashes)");
    bench::g_on = GetPrivateProfileIntA("Debug", "CrashTestMode", 0, path) != 0;
    g_engineFails = GetPrivateProfileIntA("Options", "EngineWearOn", 1, path) != 0;
    g_spareStory  = GetPrivateProfileIntA("Options", "SpareStoryCharacters", 1, path) != 0;
    g_advantage   = GetPrivateProfileIntA("Options", "PlayerAdvantage", 0, path) != 0;  g_killPassengers = GetPrivateProfileIntA("Options", "KillYourPassengers", 0, path) != 0;
    AddDefaults(path);
    for (const char* key : {"IncludeMissionVehicles", "PartsBreakOff", "WheelsCanBreak"}) MoveAboveEngineWear(path, key);
    MarkAdvantageUntested(path);
    SpaceOptions(path);
}

// The log never exceeds 500 lines: when it would, only the newest 400 are kept.
void TrimLog(const char* path) {
    static int lines = -1;
    FILE* f = nullptr;
    if (lines >= 0 && lines < 500) { lines++; return; }          // the line just written
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    std::vector<std::string> all;
    char buf[256];
    while (fgets(buf, sizeof(buf), f)) all.push_back(buf);
    fclose(f);
    lines = (int)all.size();
    if (lines <= 500) return;
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    for (size_t i = all.size() - 400; i < all.size(); i++) fputs(all[i].c_str(), f);
    fclose(f);
    lines = 400;
}

// CrashDisplay: the same lines as the log, newest at the bottom. The drawing runs on another
// thread, hence the lock.
constexpr int kShownCrashes = 8;
char    g_shown[kShownCrashes][96] = {};
int     g_shownCount = 0;
SRWLOCK g_shownLock = SRWLOCK_INIT;

void ShowCrash(const char* line) {
    AcquireSRWLockExclusive(&g_shownLock);
    if (g_shownCount == kShownCrashes) memmove(g_shown[0], g_shown[1], sizeof(g_shown) - sizeof(g_shown[0]));
    else g_shownCount++;
    strcpy_s(g_shown[g_shownCount - 1], line);
    ReleaseSRWLockExclusive(&g_shownLock);
}

void VISE_CALL DrawCrashes(void*, const vise_draw_api_v1* d) {
    bench::Draw(d);
    if (!g_crashDisplay.load() || !d || !d->draw_text || !d->draw_rect) return;
    char lines[kShownCrashes][96];
    AcquireSRWLockShared(&g_shownLock);
    const int n = g_shownCount;
    memcpy(lines, g_shown, sizeof(lines));
    ReleaseSRWLockShared(&g_shownLock);
    const float x = 20.f, y = 20.f, row = 24.f;
    auto text = [&](int i, const char* t, float r, float g, float b) {
        d->draw_text(d->ctx, x + 12.f, y + 8.f + row * i, vise_str_view_t{t, strlen(t)}, 1.f, r, g, b, 1.f, VISE_TEXT_ALIGN_LEFT);
    };
    d->draw_rect(d->ctx, x, y, 560.f, 16.f + row * (1 + (n ? n : 1)), 0.f, 0.f, 0.f, 0.6f, 6.f);
    text(0, "RelativeSpeedCrumple - last crashes", 1.f, 0.8f, 0.3f);
    if (!n) text(1, "no crash yet", 0.7f, 0.7f, 0.7f);
    for (int i = 0; i < n; i++) {
        const bool newest = i == n - 1;
        text(1 + i, lines[i], newest ? 1.f : 0.75f, newest ? 1.f : 0.75f, newest ? 1.f : 0.75f);
    }
}

// Separate log: RelativeSpeedCrumple.log, next to the .asi in Plugins.
void CrashLog(bool mine, float speedMs, float mult, int dead) {
    static char path[MAX_PATH] = "";
    if (!g_journal && !g_crashDisplay) return;
    SYSTEMTIME t; GetLocalTime(&t);
    char line[96];
    sprintf_s(line, "%02u:%02u:%02u | %s | %.0f km/h | damage x%.1f | deaths: %d",
              t.wHour, t.wMinute, t.wSecond, mine ? "your car" : "other   ", speedMs * 3.6f, mult, dead);
    if (g_crashDisplay) ShowCrash(line);
    if (!g_journal) return;
    if (!path[0] && !PluginFile("RelativeSpeedCrumple.log", path)) return;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "a") != 0 || !f) return;
    fprintf(f, "%s\n", line);
    fclose(f);
    TrimLog(path);
}

// true: Jason, Lucia and mission characters are never killed. false: everyone except you.
Native N_PARTNER {"PLAYER::_GET_PARTNER_PED",           0xDA47D31E9BE29968ull};
Native N_MODEL   {"ENTITY::GET_ENTITY_MODEL",           0x6DEF2C9A2589560Cull};

bool IsStoryPed(const Handle& ped) {
    vise_native_ctx_v1 c;
    if (Call(N_PARTNER, {}, c) && c.returns[0] == ped.lo && c.returns[1] == ped.hi) return true;
    if (Bool(N_MISSION, ped)) return true;
    if (!Call(N_MODEL, {ped.lo, ped.hi}, c)) return true;           // when in doubt, spare them
    return c.returns[0] == 0xB7431D4F0C0A634Full                    // player_jason
        || c.returns[0] == 0xA6B910D64A400959ull;                   // player_lucia
}

int KnockOutOccupants(const Handle& veh, float speedMs) {
    vise_native_ctx_v1 c;
    int people = 0, accepted = 0;
    for (int seat = -1; seat <= 6 && !g_broken; seat++) {
        if (!Call(N_SEAT, {veh.lo, veh.hi, (uint64_t)(int64_t)seat}, c)) return accepted;
        Handle ped{c.returns[0], c.returns[1]};
        if (!ped.valid() || Bool(N_IS_PLAYER, ped)) continue;
        if (g_spareStory && IsStoryPed(ped)) continue;
        people++;
        // health 0: the occupant dies
        if (Call(N_KILL, {ped.lo, ped.hi, 0, 0, 0, 0, 0}, c)) accepted++;
    }
    Log(VISE_LOG_INFO, "DEATH: crash at %.0f km/h, %d person(s), %d accepted", speedMs * 3.6f, people, accepted);
    return accepted;
}

// Walls and scenery: only the speed INTO the surface counts (grazing a wall at 200 km/h is not a
// 200 km/h crash). Three short rays look ahead of the car along its path (centre and both sides).
Native N_PROBE {"SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE", 0x5CE1AA79C886F927ull};
Native N_PROBE_RESULT {"SHAPETEST::GET_SHAPE_TEST_RESULT", 0xAEF704E212175383ull};

uint64_t PackXY(float x, float y) { return AsF(x) | (AsF(y) << 32); }

// Returns the speed (m/s) towards what lies ahead, 0 if the way is clear, -1 if it could not look.
float SpeedIntoObstacle(const Handle& car, const V3& p, const V3& v) {
    const float speed = std::sqrt(Dot(v, v));
    const float flat = std::sqrt(v.x * v.x + v.y * v.y);
    if (flat < 1.f) return -1.f;                                   // falling straight down
    const float reach = speed * 0.6f + 3.f;                        // about 0.6 s ahead
    const V3 dir{v.x / speed, v.y / speed, v.z / speed};
    float best = 0.f;
    for (int side = -1; side <= 1; side++) {
        const V3 a{p.x - v.y / flat * 0.9f * side, p.y + v.x / flat * 0.9f * side, p.z};
        const V3 b{a.x + dir.x * reach, a.y + dir.y * reach, a.z + dir.z * reach};
        vise_native_ctx_v1 c;
        // flags 1 | 16 = map and objects (cars are handled by the relative speed); 7 = default options
        if (!Call(N_PROBE, {PackXY(a.x, a.y), AsF(a.z), PackXY(b.x, b.y), AsF(b.z), 1 | 16, car.lo, car.hi, 7}, c)) return -1.f;
        const int32_t probe = (int32_t)c.returns[0];
        if (probe == 0) return -1.f;
        int32_t hit = 0;
        alignas(16) float pos[4] = {}, normal[4] = {};
        alignas(16) uint64_t entity[2] = {};
        if (!Call(N_PROBE_RESULT, {(uint64_t)(uint32_t)probe, (uint64_t)(uintptr_t)&hit, (uint64_t)(uintptr_t)pos,
                                   (uint64_t)(uintptr_t)normal, (uint64_t)(uintptr_t)entity, 0}, c)) return -1.f;
        if ((int32_t)c.returns[0] != 2) return -1.f;               // 2 = result ready
        if (!hit) continue;
        const float into = std::fabs(v.x * normal[0] + v.y * normal[1] + v.z * normal[2]);
        if (std::isfinite(into) && into > best) best = into < speed ? into : speed;
    }
    return best;
}

void UpdateImpactSpeeds(float dt) {
    vise_native_ctx_v1 c;
    if (!Call(N_PLAYER_PED, {}, c)) return;
    Handle ped{c.returns[0], c.returns[1]};
    V3 me;
    if (!ped.valid() || !ReadV3(N_COORDS, ped, 1, me)) return;

    int n = 0;
    for (Car& car : g_cars) {
        if (!car.used) continue;   // cars left alone still count as obstacles (nothing is changed on them)
        Snap& s = g_snap[n];
        V3 d;
        if (car.lastSeen != g_poll || !(car.close || car.mine) || !ReadV3(N_COORDS, car.h, 1, s.p) ||
            (d = Sub(s.p, me), Dot(d, d) > 100.f * 100.f)) {
            car.peakSpeed = 0.f; car.hold = 0.f; car.hasV = false;
            continue;
        }
        s.car = &car;
        s.d2 = Dot(d, d);
        n++;
    }

    int kept = 0;
    for (int i = 0; i < n; i++) {
        Car& car = *g_snap[i].car;
        if (ReadV3(N_VELOCITY, car.h, (uint64_t)-1, g_snap[i].v)) g_snap[kept++] = g_snap[i];
        else { car.peakSpeed = 0.f; car.hold = 0.f; car.hasV = false; }
    }
    n = kept;

    for (int i = 0; i < n && !g_broken; i++) {
        Car& car = *g_snap[i].car;
        float rel = -1.f;
        for (int j = 0; j < n; j++) {
            if (i == j) continue;
            V3 d = Sub(g_snap[j].p, g_snap[i].p), w = Sub(g_snap[j].v, g_snap[i].v);
            float dist2 = Dot(d, d), w2 = Dot(w, w);
            if (dist2 > 25.f * 25.f || w2 < 1.f) continue;
            float t = -Dot(d, w) / w2;                        // time before the closest point
            if (t <= 0.f || (t > 0.8f && dist2 > 7.f * 7.f)) continue;
            V3 miss{d.x + w.x * t, d.y + w.y * t, d.z + w.z * t};
            if (Dot(miss, miss) > 3.5f * 3.5f) continue;      // they will pass each other without touching
            float speed = std::sqrt(w2);
            if (speed > rel) rel = speed;
        }
        // no car on a collision course: for the player's car, look for a wall or an object ahead
        float alone = std::sqrt(Dot(g_snap[i].v, g_snap[i].v));
        if (rel < 0.f && car.mine && alone > 60.f / 3.6f) {
            const float into = SpeedIntoObstacle(car.h, g_snap[i].p, g_snap[i].v);
            if (into > 0.f) rel = into;            // held like a car impact
            else if (into == 0.f) alone = 0.f;     // the way is clear
        }
        if (rel >= 0.f) {
            if (car.hold <= 0.f || rel > car.peakSpeed) car.peakSpeed = rel;
            car.hold = 0.7f;                                   // hold the value during the impact
        } else if (car.hold > 0.f) {
            car.hold -= dt;
        } else {
            float decayed = car.peakSpeed - 40.f * dt;
            car.peakSpeed = alone > decayed ? alone : decayed;
        }
        float want = StiffnessFor(car.own, FinalMult(car.peakSpeed, car.mine));
        if (!car.skip && (car.applied < 0.f || std::fabs(want - car.applied) > car.applied * 0.05f)) SetScale(car, want);

        // a sudden change of velocity = a real crash (braking is much gentler)
        const V3 now = g_snap[i].v;
        V3 jump = Sub(now, V3{car.vx, car.vy, car.vz});
        bool hit = car.hasV && Dot(jump, jump) > 4.f * 4.f;
        car.vx = now.x; car.vy = now.y; car.vz = now.z; car.hasV = true;
        int dead = 0;
        if (car.koWait > 0.f) car.koWait -= dt;
        else if (hit && !car.skip && (car.mine ? g_killPassengers : g_killOthers)) {   // each side has its option
            float limit = (95.f + (float)(GetTickCount64() * 7 % 11)) / 3.6f;
            if (car.peakSpeed > limit) { dead = KnockOutOccupants(car.h, car.peakSpeed); car.koWait = 5.f; }
        }
        if (hit && g_crashKillsEngine && car.peakSpeed > 150.f / 3.6f &&
            (car.mine || !car.mission || g_crashKillsMissionEngine)) KillEngine(car);
        if (car.logWait > 0.f) car.logWait -= dt;
        else if (hit && !car.skip) { CrashLog(car.mine, car.peakSpeed, FinalMult(car.peakSpeed, car.mine), dead); car.logWait = 1.f; }
    }
}

bool GameInFront() {
    HWND fg = GetForegroundWindow(); DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// ---------------------------------------------------------------- settings --
// plugins\RealisticDamage\RealisticDamage.ini, written with the defaults the first time and
// read again whenever it changes (a couple of seconds, game running).
char g_iniPath[MAX_PATH] = {};
FILETIME g_iniTime = {};

const char kDefaultIni[] =
"; RealisticDamage - cars crumple and break like real ones (VISE plugin by LoronsoDev)\r\n"
"; Edit and save while the game runs: changes apply within about 2 seconds.\r\n"
"; With VISE Menu installed the same settings are under Extensions & Custom Menus.\r\n"
"\r\n"
"[RealisticDamage]\r\n"
"; 1 = on, 0 = off (Ctrl+Shift+D toggles in game)\r\n"
"Enabled=1\r\n"
"\r\n"
"; How much more the bodywork crumples than in the base game (1 = base game, 0.5 = stiffer).\r\n"
"; Up to 20 for fun; past about 4 each step adds less.\r\n"
";   YourCarDeformation:   the car you are in\r\n"
";   OtherCarsDeformation: every other car around you\r\n"
"YourCarDeformation=2\r\n"
"OtherCarsDeformation=3\r\n"
"\r\n"
"; Bumpers, doors and bonnets can come off.\r\n"
"PartsBreakOff=1\r\n"
"\r\n"
"; Wheels can bend and break off on heavy hits.\r\n"
"WheelsCanBreak=1\r\n"
"\r\n"
"; Also change cars that belong to a mission (can make some missions harder).\r\n"
"; The car you drive is always included.\r\n"
"IncludeMissionVehicles=0\r\n"
"\r\n"
"; A damaged engine keeps failing: below this health (where the game warns) it wears down while\r\n"
"; it runs until it dies (at 0 the game stops it for good until the car is repaired).\r\n"
"EngineKeepsFailing=1\r\n"
"EngineFailsBelowPercent=70\r\n"
"; Minutes of ordinary driving from there until it dies.\r\n"
"EngineDiesAfterMinutes=7\r\n"
"; How fast it wears: x this when idling, plus x this more at 100 km/h (0.2 and 0.2 = x0.4 at 100 km/h).\r\n"
"EngineWearIdle=0.2\r\n"
"EngineWearExtraAt100Kmh=0.2\r\n"
"; At the bottom it hangs on this many seconds of running (smoking, barely alive) before it dies.\r\n"
"EngineLastGaspSeconds=15\r\n";

float IniF(const char* key, float def, float lo, float hi) {
    char buf[64];
    GetPrivateProfileStringA("RealisticDamage", key, "", buf, sizeof(buf), g_iniPath);
    if (!buf[0]) return def;
    char* end = nullptr;
    float v = strtof(buf, &end);
    if (end == buf || !std::isfinite(v)) return def;
    return v < lo ? lo : v > hi ? hi : v;
}

void SyncMenu();
void LoadSettings(bool first) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExA(g_iniPath, GetFileExInfoStandard, &fa)) {
        if (!first) return;
        FILE* f = nullptr;
        if (fopen_s(&f, g_iniPath, "wb") == 0 && f) { fwrite(kDefaultIni, 1, sizeof(kDefaultIni) - 1, f); fclose(f); }
        if (!GetFileAttributesExA(g_iniPath, GetFileExInfoStandard, &fa)) return;
    }
    if (!first && CompareFileTime(&fa.ftLastWriteTime, &g_iniTime) == 0) return;
    g_iniTime = fa.ftLastWriteTime;
    g_multMine       = IniF("YourCarDeformation", 2.0f, 0.5f, 20.f);
    g_multOthers     = IniF("OtherCarsDeformation", 3.0f, 0.5f, 20.f);
    g_partsBreak     = IniF("PartsBreakOff", 1.f, 0.f, 1.f) >= 0.5f;
    g_wheelsBreak    = IniF("WheelsCanBreak", 1.f, 0.f, 1.f) >= 0.5f;
    bool mission     = IniF("IncludeMissionVehicles", 0.f, 0.f, 1.f) >= 0.5f;
    if (mission != g_includeMission) { g_includeMission = mission; for (Car& c : g_cars) if (c.used && c.skip) c = Car{}; }
    g_engineFails    = IniF("EngineKeepsFailing", 1.f, 0.f, 1.f) >= 0.5f;
    g_engineBelow    = IniF("EngineFailsBelowPercent", 70.f, 1.f, 99.f) / 100.f;
    g_engineMinutes  = IniF("EngineDiesAfterMinutes", 7.f, 0.5f, 60.f);
    g_wearIdle       = IniF("EngineWearIdle", 0.2f, 0.f, 10.f);
    g_wearAt100      = IniF("EngineWearExtraAt100Kmh", 0.2f, 0.f, 10.f);
    g_lastGasp       = IniF("EngineLastGaspSeconds", 15.f, 0.f, 120.f);
    g_enabled = IniF("Enabled", 1.f, 0.f, 1.f) >= 0.5f;
    if (first)
        Log(VISE_LOG_INFO, "RelativeSpeedCrumple: settings: deformation x%.2f (your car) / x%.2f (others), parts break off %s, wheels can break %s, mission cars %s, engines fail below %.0f%% in %.1f min (%s)",
            g_multMine, g_multOthers, g_partsBreak ? "on" : "off", g_wheelsBreak ? "on" : "off", g_includeMission ? "included" : "left alone", g_engineBelow * 100.f, g_engineMinutes, g_engineFails ? "on" : "off");
    SyncMenu();
}

void InitSettingsPath() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)&InitSettingsPath, &self)) return;
    char path[MAX_PATH];
    if (!GetModuleFileNameA(self, path, MAX_PATH)) return;
    char* slash = strrchr(path, '\\'); if (!slash) return;
    *(slash + 1) = 0;
    // VISE loads plugins from shadow copies in plugins\.vise-hot (for hot reload): the
    // settings belong next to the real plugin, so step out of that folder
    size_t len = strlen(path);
    const char kHot[] = "\\.vise-hot\\";
    if (len >= sizeof(kHot) - 1 && _stricmp(path + len - (sizeof(kHot) - 1), kHot) == 0)
        path[len - (sizeof(kHot) - 2)] = 0;                // keep the backslash before ".vise-hot"
    char dir[MAX_PATH]; sprintf_s(dir, "%sRealisticDamage", path);
    CreateDirectoryA(dir, nullptr);
    sprintf_s(g_iniPath, "%s\\RealisticDamage.ini", dir);
}

// ------------------------------------------------------------- VISE menu --
// A submenu under "Extensions & Custom Menus" in VISE Menu (F4 / Insert). Menu callbacks
// run on the overlay thread: they only write the ini and ask the script thread to reload,
// so the menu and the file always agree. Without vise-menu.asi nothing of this runs.
const vise_menu_ext_v1* g_menu = nullptr;
bool g_menuOn = false;
int g_menuTries = 0;
std::atomic<bool> g_reloadNow{false}, g_resetNow{false};
vise_menu_ext_handle_t g_mDummy = 0;   // rows nobody changes later (the API needs a handle out)
const char kPage[] = "loronsodev_realisticdamage";
vise_menu_ext_handle_t g_mSub = 0, g_mEnabled = 0, g_mMultMine = 0, g_mMultOthers = 0, g_mParts = 0, g_mWheels = 0, g_mMission = 0, g_mEngine = 0, g_mEngBelow = 0, g_mEngMin = 0, g_mWearIdle = 0, g_mWearAt100 = 0, g_mLastGasp = 0;

void IniPut(const char* key, const char* value) {
    if (g_iniPath[0]) WritePrivateProfileStringA("RealisticDamage", key, value, g_iniPath);
    g_reloadNow = true;
}
void IniPutF(const char* key, float v) { char b[32]; sprintf_s(b, "%.2f", v); IniPut(key, b); }
void IniPutI(const char* key, int v) { char b[32]; sprintf_s(b, "%d", v); IniPut(key, b); }

void VISE_CALL OnEnabled(void*, int32_t v) { IniPutI("Enabled", v ? 1 : 0); }
void VISE_CALL OnMultMine(void*, float v) { IniPutF("YourCarDeformation", v); }
void VISE_CALL OnMultOthers(void*, float v) { IniPutF("OtherCarsDeformation", v); }
void VISE_CALL OnParts(void*, int32_t v) { IniPutI("PartsBreakOff", v ? 1 : 0); }
void VISE_CALL OnWheels(void*, int32_t v) { IniPutI("WheelsCanBreak", v ? 1 : 0); }
void VISE_CALL OnMission(void*, int32_t v) { IniPutI("IncludeMissionVehicles", v ? 1 : 0); }
void VISE_CALL OnEngine(void*, int32_t v) { IniPutI("EngineKeepsFailing", v ? 1 : 0); }
void VISE_CALL OnEngBelow(void*, int32_t v) { IniPutI("EngineFailsBelowPercent", v); }
void VISE_CALL OnEngMin(void*, float v) { IniPutF("EngineDiesAfterMinutes", v); }
void VISE_CALL OnWearIdle(void*, float v) { IniPutF("EngineWearIdle", v); }
void VISE_CALL OnWearAt100(void*, float v) { IniPutF("EngineWearExtraAt100Kmh", v); }
void VISE_CALL OnLastGasp(void*, float v) { IniPutF("EngineLastGaspSeconds", v); }
void VISE_CALL OnReset(void*) { g_resetNow = true; }

const vise_menu_ext_v1* ResolveMenu() {
    HMODULE m = GetModuleHandleW(L"vise-menu.asi");
    if (!m) return nullptr;
    auto get = reinterpret_cast<vise_menu_get_ext_v1_fn>(GetProcAddress(m, "vise_menu_get_ext_v1"));
    const vise_menu_ext_v1* ext = get ? get() : nullptr;
    if (!vise_menu_ext_compatible(ext) || !vise_menu_ext_has_value_items(ext)) return nullptr;
    return ext;
}

void TryAttachMenu() {
    if (g_menuOn || g_menuTries > 60) return;      // vise-menu loads after us: try for about a minute
    g_menuTries++;
    const vise_menu_ext_v1* m = ResolveMenu();
    if (!m) return;
    if (m->register_submenu(kPage, "Realistic Damage", "Cars crumple and break like real ones (LoronsoDev). Saved to RealisticDamage.ini.", &g_mSub) != VISE_OK) return;
    g_menu = m;
    m->register_header(kPage, "Crashes", &g_mDummy);
    m->register_toggle(kPage, "Enabled", "Switch the mod on or off (also Ctrl+Shift+D).", g_enabled ? 1 : 0, OnEnabled, nullptr, &g_mEnabled);
    m->register_float(kPage, "Your car deformation (x)", "How much more your car crumples than in the base game (1 = base game, below 1 = stiffer).",
                      g_multMine, 0.5f, 20.f, 0.25f, OnMultMine, nullptr, &g_mMultMine);
    m->register_float(kPage, "Other cars deformation (x)", "How much more every other car crumples than in the base game (1 = base game, below 1 = stiffer).",
                      g_multOthers, 0.5f, 20.f, 0.25f, OnMultOthers, nullptr, &g_mMultOthers);
    m->register_toggle(kPage, "Parts break off", "Bumpers, doors and bonnets can come off.", g_partsBreak ? 1 : 0, OnParts, nullptr, &g_mParts);
    m->register_toggle(kPage, "Wheels can break", "Wheels can bend and break off on heavy hits.", g_wheelsBreak ? 1 : 0, OnWheels, nullptr, &g_mWheels);
    m->register_toggle(kPage, "Mission cars too", "Also change cars that belong to a mission. The car you drive is always included.",
                       g_includeMission ? 1 : 0, OnMission, nullptr, &g_mMission);
    m->register_header(kPage, "Engine", &g_mDummy);
    m->register_toggle(kPage, "Damaged engines keep failing", "Below the threshold an engine wears down while it runs until it dies (the game then stops it until the car is repaired).",
                       g_engineFails ? 1 : 0, OnEngine, nullptr, &g_mEngine);
    m->register_int(kPage, "Starts failing below (%)", "Engine health under which it keeps failing (the game warns at 70%).", (int32_t)std::lround(g_engineBelow * 100.f), 1, 99, 1, OnEngBelow, nullptr, &g_mEngBelow);
    m->register_float(kPage, "Dies after (minutes)", "Minutes of ordinary driving from the threshold until it dies.", g_engineMinutes, 0.5f, 60.f, 0.5f, OnEngMin, nullptr, &g_mEngMin);
    m->register_float(kPage, "Wear when idling (x)", "How fast it wears with the car standing still.", g_wearIdle, 0.f, 10.f, 0.1f, OnWearIdle, nullptr, &g_mWearIdle);
    m->register_float(kPage, "Extra wear at 100 km/h (x)", "How much faster it wears the faster you drive (added at 100 km/h).", g_wearAt100, 0.f, 10.f, 0.1f, OnWearAt100, nullptr, &g_mWearAt100);
    m->register_float(kPage, "Last gasp (seconds)", "At the bottom it hangs on this many seconds of running (smoking, barely alive) before it dies.",
                      g_lastGasp, 0.f, 120.f, 1.f, OnLastGasp, nullptr, &g_mLastGasp);
    m->register_action(kPage, "Reset to defaults", "Writes the default settings back to RealisticDamage.ini.", OnReset, nullptr, &g_mDummy);
    g_menuOn = true;
    Log(VISE_LOG_INFO, "RelativeSpeedCrumple: submenu added to VISE Menu (Extensions & Custom Menus)");
}

void SyncMenu() {
    if (!g_menuOn || !g_menu) return;
    const vise_menu_ext_v1* m = g_menu;
    if (g_mEnabled) m->set_toggle_state(g_mEnabled, g_enabled ? 1 : 0);
    if (g_mMultMine) m->set_float(g_mMultMine, g_multMine);
    if (g_mMultOthers) m->set_float(g_mMultOthers, g_multOthers);
    if (g_mParts) m->set_toggle_state(g_mParts, g_partsBreak ? 1 : 0);
    if (g_mWheels) m->set_toggle_state(g_mWheels, g_wheelsBreak ? 1 : 0);
    if (g_mMission) m->set_toggle_state(g_mMission, g_includeMission ? 1 : 0);
    if (g_mEngine) m->set_toggle_state(g_mEngine, g_engineFails ? 1 : 0);
    if (g_mEngBelow) m->set_int(g_mEngBelow, (int32_t)std::lround(g_engineBelow * 100.f));
    if (g_mEngMin) m->set_float(g_mEngMin, g_engineMinutes);
    if (g_mWearIdle) m->set_float(g_mWearIdle, g_wearIdle);
    if (g_mWearAt100) m->set_float(g_mWearAt100, g_wearAt100);
    if (g_mLastGasp) m->set_float(g_mLastGasp, g_lastGasp);
}

void DetachMenu() {
    if (g_menuOn && g_menu && g_mSub) g_menu->unregister_submenu(g_mSub);
    g_menuOn = false; g_menu = nullptr;
}

void VISE_CALL Script(void*) {
    bool wasOn = false;
    InitScaleReader();
    ULONGLONG lastStep = 0, lastFrame = GetTickCount64();
    while (g_running.load()) {
        g_host->script_wait(g_host->ctx, 0);
        ULONGLONG now = GetTickCount64();
        float dt = (float)(now - lastFrame) / 1000.f; if (dt > 0.2f) dt = 0.2f;
        lastFrame = now;
        bench::Frame(dt);
        // every frame: the player's engine, in tiny steps
        if (!g_broken && g_enabled.load() && EngineFeatures() && g_mine.valid()) {
            Car* car = Find(g_mine);
            if (car && car->mine && !car->skip) EngineWear(*car, 0.0003f, dt);
        }
        // impact speed of all nearby cars, about 30 times a second
        static float sinceImpact = 0.f;
        sinceImpact += dt;
        if (!g_broken && g_enabled.load() && sinceImpact >= 0.033f) {
            UpdateImpactSpeeds(sinceImpact);
            sinceImpact = 0.f;
        }
        if (now - lastStep < (ULONGLONG)kPollMs) continue;
        lastStep = now;
        static bool optionsRead = false;          // ini read once, at startup
        if (!optionsRead) { optionsRead = true; LoadOptions(); }
        if (g_resetNow.exchange(false) && g_iniPath[0]) {
            DeleteFileA(g_iniPath);
            LoadSettings(true);
            Log(VISE_LOG_INFO, "RelativeSpeedCrumple: settings reset to defaults");
        }
        if (g_iniPath[0] && g_reloadNow.exchange(false)) LoadSettings(false);   // no more periodic re-reading

        if (g_broken) continue;
        if (!g_enabled.load()) { if (wasOn) { RestoreAll(); wasOn = false; } continue; }
        wasOn = true;
        Step();
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (!vise_host_compatible(host) || !info) return VISE_ERR_ABI_MISMATCH;
    g_host = host;
    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR; info->abi_minor = VISE_ABI_MINOR;
    static const char kName[] = "RelativeSpeedCrumple", kVer[] = "1.0.0", kAuthor[] = "Kainey";
    info->name = {kName, sizeof(kName) - 1}; info->version = {kVer, sizeof(kVer) - 1}; info->author = {kAuthor, sizeof(kAuthor) - 1};

    // the hashes above were read for 1.0.2.1 and are called by hash; the names only serve this
    // check. Some VISE setups name a native differently (or not at all): note it and go on, a
    // native the game really lacks fails on its first call and turns the mod off cleanly
    for (Native* n : kAll) {
        uint64_t h = 0;
        if (host->resolve_native_name(host->ctx, {n->name, strlen(n->name)}, &h) != VISE_OK || h != n->hash)
            Log(VISE_LOG_INFO, "RelativeSpeedCrumple: VISE's native map does not list %s as 0x%016llX; using the hash", n->name, (unsigned long long)n->hash);
    }
    vise_target_image_info_v1 ti{}; ti.size = sizeof(ti);
    if (host->target_image(host->ctx, &ti) == VISE_OK && ti.build.len &&
        !(ti.build.len == 7 && memcmp(ti.build.data, "1.0.2.1", 7) == 0)) {
        Log(VISE_LOG_WARN, "RelativeSpeedCrumple: game build is not 1.0.2.1; not starting");
        return VISE_ERR_NOT_SUPPORTED;
    }
    bench::Init();
    // defaults are the values written at the top of this file
    if (host->register_script(host->ctx, Script, nullptr, &g_script) != VISE_OK) return VISE_ERR_UNAVAILABLE;
    if (host->register_hud(host->ctx, DrawCrashes, nullptr, &g_hud) != VISE_OK)
        Log(VISE_LOG_WARN, "RelativeSpeedCrumple: no on-screen window (overlay off); CrashDisplay will show nothing");
    Log(VISE_LOG_INFO, "RelativeSpeedCrumple 1.0.0 by Kainey loaded");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    g_running = false;
    DetachMenu();
    if (host && vise_handle_valid(g_hud)) host->unregister_hud(host->ctx, g_hud);
    if (host && vise_handle_valid(g_script)) host->unregister_script(host->ctx, g_script);
    g_host = nullptr;
}
