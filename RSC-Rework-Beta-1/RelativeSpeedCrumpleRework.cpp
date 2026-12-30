// RelativeSpeedCrumpleRework.asi by Kainey - based on RealisticDamage by LoronsoDev (MIT License).
//
// Rework of RelativeSpeedCrumple: body damage follows the "wall speed" of ImpactFormula.h (only the
// speed into the surface counts, and two cars share it half each), and so does the engine killed
// by a crash and the deaths. The relative speed is only shown in the log.
// Do not run it together with RelativeSpeedCrumple: both would set the same cars.
//
// Modifications Copyright (c) 2026 Kainey.
//
// CREDITS: RelativeSpeedCrumpleRework is based on the mod RealisticDamage by LoronsoDev. The original
// work is his; see the LICENSE and CREDITS.md files.
// Added by Kainey: damage that grows with the impact speed (relative speed between cars, walls),
// occupant injuries, engine effects, crash log and RelativeSpeedCrumpleRework.ini.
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
#include "ImpactFormula.h"
#include "WheelWatch.h"

// Debug options (CrashLog, CrashDisplay, CarMarkers, IndestructibleEngine, TyreDisplay, WheelKeys):
// left out of the public version. Build with -DCRUMPLE_DEBUG_TOOLS=ON to get them. CrashTestMode is always there.
#ifndef CRUMPLE_DEBUG_TOOLS
#define CRUMPLE_DEBUG_TOOLS 0
#endif

namespace {

constexpr bool kDebugTools = CRUMPLE_DEBUG_TOOLS != 0;

// ---------------------------------------------------------------- settings --
constexpr int kPollMs     = 500;            // the cars around are listed and sorted twice a second
constexpr int kMaxCars    = 256;
constexpr int kForgetPolls = 40;           // ~20 s without being near: forget the car
float g_multMine       = 2.0f;              // settings: YourCarDeformation
float g_multOthers     = 3.0f;              // settings: OtherCarsDeformation
bool  g_partsBreak     = false;             // settings: StrongerParts=0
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
    if (!g_broken) { g_broken = true; Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework: turned off: %s", why); }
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
    if (st != VISE_OK) { Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework: %s -> %s", n.name, vise_status_name(st)); Break("a native call failed"); return false; }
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
    if (!g_base) { Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework: game image not found; each car's own scale taken as 1.0"); return; }
    if (Matches(g_base + kRvaEntity, kSigEntity, 16) && Matches(g_base + kRvaDamageObj, kSigDamageObj, 16) &&
        Matches(g_base + kRvaSetter, kSigSetter, 16)) {
        g_entityFn = (EntityFn)(g_base + kRvaEntity);
        g_damageObjFn = (DamageObjFn)(g_base + kRvaDamageObj);
    } else {
        Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework: game code differs from 1.0.2.1; each car's own scale taken as 1.0");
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
// Direction of the last crash: the mod's (predicted) next to the game's. Log only, the damage never
// uses it. See WatchDirections.
struct Direction {
    bool  has = false;                    // the mod predicted one
    float n[3] = {}, v[3] = {};           // the mod's direction, and the speed it was worked out from (m/s)
    float share = 1.f;                    // 0.5 between two cars, 1 against a wall
    bool  watching = false, hasBefore = false, fresh = false;
    float before[3] = {}, game[3] = {};   // the game's answer before the crash, and the first new one
    ULONGLONG crashAt = 0, freshAt = 0;   // crashAt: 0 = no crash waiting for its line
    unsigned shown = 0;                   // the crash in the window (0 = not shown)
    float wallMs = 0.f;                   // the mod's wall speed when the crash was logged
};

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
    bool followed = false;  // its impact speed was worked out on the last pass (CarMarkers)
    bool close = false;     // among the closest cars at the last list refresh
    float peakSpeed = 0.f;
    float vx = 0.f, vy = 0.f, vz = 0.f;   // velocity on the previous pass
    bool hasV = false;
    float logWait = 0.f;    // only one log line per crash
    float koWait = 0.f;     // avoids triggering again during the same crash
    float hold = 0.f;       // seconds during which the impact speed is held
    impact::Tracker wall;   // wall speed of the coming crash (ImpactFormula.h): sets the deformation
    Direction dir;          // log only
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
// NOTE - damage scale (wall speed -> result):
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
bool g_crashKillsEngine = false;   // a crash above kEngineKmh kills the engine
constexpr float kEngineKmh = 100.f;       // wall speed (the one the body damage uses), Kainey's choice
constexpr float kDeathKmh = 60.f;         // same, for the people in the cars
bool g_crashKillsMissionEngine = false;   // same, on mission vehicles (independent of the deformation option)
float FinalMult(float speedMs, bool mine) { return SpeedMult(speedMs) * (mine && g_advantage ? 0.5f : 1.f); }

void Apply(Car& car) {
    vise_native_ctx_v1 c;
    bool known = false;
    float cur = ReadScale(car.h, known);
    if (car.applied < 0.f) car.own = cur;                                   // first time
    else if (known && std::fabs(cur - car.applied) > 1e-4f) car.own = cur;  // something else changed it since
    float mult = FinalMult(car.wall.speed, car.mine);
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
Native N_FORWARD {"ENTITY::GET_ENTITY_FORWARD_VECTOR", 0xA44F6468DBED263Full};

struct V3 { float x = 0.f, y = 0.f, z = 0.f; };

bool ReadV3(const Native& n, const Handle& h, uint64_t arg, V3& out) {
    vise_native_ctx_v1 c;
    if (!Call(n, {h.lo, h.hi, arg}, c)) return false;
    memcpy(&out, c.returns, sizeof(out));
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

float Len(const V3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
V3 Sub(const V3& a, const V3& b) { return V3{a.x - b.x, a.y - b.y, a.z - b.z}; }
float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

struct Snap { Car* car; V3 p, v; float d2; V3 fwd; int fwdRead; };   // fwdRead: 0 not yet, 1 ok, -1 failed

// The way a car points, read at most once per pass and only for cars about to meet another.
bool Forward(Snap& s) {
    if (s.fwdRead == 0) {
        vise_native_ctx_v1 c;
        s.fwdRead = -1;
        if (Call(N_FORWARD, {s.car->h.lo, s.car->h.hi}, c)) {
            memcpy(&s.fwd, c.returns, sizeof(s.fwd));
            if (std::isfinite(s.fwd.x) && std::isfinite(s.fwd.y)) s.fwdRead = 1;
        }
    }
    return s.fwdRead == 1;
}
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

// Occupants are killed by crashes above kDeathKmh of wall speed.
Native N_SEAT      {"VEHICLE::GET_PED_IN_VEHICLE_SEAT", 0x8F49AC9944BF22DDull};
Native N_IS_PLAYER {"PED::IS_PED_A_PLAYER",             0x73934974EDACB3CBull};
Native N_KNOCKOUT  {"PED::_SET_KNOCKED_OUT_STATE",      0x01FA1D628C520E9Dull};

Native N_CAN_INCAP {"PED::SET_PED_CAN_BE_INCAPACITATED", 0x2753BEA2BB08AA07ull};
Native N_INCAP     {"PED::_FORCE_AI_INCAPACITATION",    0xCE9DC6B2D62696E0ull};

Native N_KO_TASK {"TASK::TASK_KNOCKED_OUT", 0xF5B6A5D706FBD80Full};

Native N_KILL {"ENTITY::SET_ENTITY_HEALTH", 0x742054EA53D89812ull};

// true: Jason, Lucia and mission characters are never killed. false: everyone except you.
bool g_spareStory = true;
bool g_strongEngine = false;        // IndestructibleEngine: see ProtectEngine
bool g_tyreDisplay = false;         // TyreDisplay: see DrawTyres
bool g_wheelKeys = kDebugTools;            // WheelKeys: see WheelKeysPressed
int  g_throwAngle = (int)wheels::kThrowAngle;   // WheelThrowAngle (debug build only), degrees outwards
bool g_stuckEject = false;          // StuckWheelEject: see WatchWheels
bool g_stuckBurst = false;          // StuckWheelBurst: see WatchWheels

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
    sprintf_s(out, "%.*s; 1 = the people in other cars die in crashes above 60 km/h of EBS (0 = they never do)\nKillOtherCarPassengers=1\n%s",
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

// 1 leaves the parts as the game has them; 0 calls ENABLE_VEHICLE_PART_BREAKING.
#define STRONGER_PARTS_NOTE \
    "; 1 = bonnet, doors and bumpers are better attached, for better-looking crashes (0 = they come off more easily)\n" \
    "; (even with 1, a crash can still tear them off, and the headlights can still fall off)\n"
// Older ini: PartsBreakOff becomes StrongerParts, its opposite. The player's choice is kept.
void RenamePartsOption(const char* path) {
    const int old = GetPrivateProfileIntA("Options", "PartsBreakOff", 7, path);
    if (old == 7) return;
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1) return;
    std::string s = text;
    const size_t nl = s.find("\nPartsBreakOff");
    if (nl == std::string::npos) return;
    size_t from = nl + 1, end = s.find('\n', from);
    end = end == std::string::npos ? s.size() : end + 1;
    while (from >= 2) {                                   // up over its comment lines
        const size_t up = s.rfind('\n', from - 2);
        const size_t prev = up == std::string::npos ? 0 : up + 1;
        if (s[prev] != ';') break;
        from = prev;
    }
    std::string now;
    if (GetPrivateProfileIntA("Options", "StrongerParts", 7, path) == 7)
        now = std::string(STRONGER_PARTS_NOTE) + (old ? "StrongerParts=0\n" : "StrongerParts=1\n");
    s.replace(from, end - from, now);
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(s.c_str(), f);
    fclose(f);
}

// Writes "; default: N" just above each option that does not have it yet (new or older ini).
// Keep these values the same as the ones in LoadOptions.
struct IniDefault { const char* key; int value; };
constexpr IniDefault kIniDefaults[] = {
    {"EngineWearOn", 1}, {"KillOtherCarPassengers", 1}, {"KillYourPassengers", 0}, {"SpareStoryCharacters", 1},
    {"PlayerAdvantage", 0}, {"IncludeMissionVehicles", 0}, {"StrongerParts", 1}, {"WheelsCanBreak", 1}, {"StuckWheelBurst", 0}, {"StuckWheelEject", 0}, {"WheelThrowAngle", 5},
    {"CrashKillsEngine", 0}, {"CrashKillsMissionEngine", 0}, {"CrashLog", 0}, {"CrashDisplay", 0}, {"CarMarkers", 0}, {"IndestructibleEngine", 0}, {"TyreDisplay", 0}, {"WheelKeys", 1},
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

// Older ini: the experimental options get their own section, just above [Debug]. Each one moves with
// its comment lines and keeps its value.
void MoveToExperimental(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1 || strstr(text, "[Experimental]")) return;
    std::string s = text, moved = "[Experimental]\n";
    if (!s.empty() && s.back() != '\n') s += '\n';
    for (const char* key : {"PlayerAdvantage", "StuckWheelBurst", "StuckWheelEject", "WheelThrowAngle"}) {
        const size_t nl = s.find(std::string("\n") + key + "=");
        if (nl == std::string::npos) continue;
        size_t from = nl + 1;
        while (from >= 2) {                               // up over the comment lines
            const size_t up = s.rfind('\n', from - 2);
            const size_t prev = up == std::string::npos ? 0 : up + 1;
            if (s[prev] != ';') break;
            from = prev;
        }
        const size_t end = s.find('\n', nl + 1) + 1;
        moved += s.substr(from, end - from);
        s.erase(from, end - from);
    }
    const size_t debug = s.find("[Debug]");
    s.insert(debug == std::string::npos ? s.size() : debug, moved);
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

// Settings: RelativeSpeedCrumpleRework.ini (created if missing, read once, at startup).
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
std::atomic<bool> g_carMarkers{false};                   // CarMarkers: a marker above each car followed
char     g_optionsPath[MAX_PATH] = "";

// Reads every option and writes nothing. An option that is not in the file keeps its value.
void ReadOptions() {
    const char* path = g_optionsPath;
    auto on = [&](const char* section, const char* key, bool now) { return GetPrivateProfileIntA(section, key, now, path) != 0; };
    g_includeMission = on("Options", "IncludeMissionVehicles", g_includeMission);
    g_partsBreak     = !on("Options", "StrongerParts", !g_partsBreak);
    g_wheelsBreak    = on("Options", "WheelsCanBreak", g_wheelsBreak);
    g_stuckEject     = on("Experimental", "StuckWheelEject", g_stuckEject);
    g_stuckBurst     = on("Experimental", "StuckWheelBurst", g_stuckBurst);
    if (kDebugTools) g_throwAngle = std::clamp((int)GetPrivateProfileIntA("Experimental", "WheelThrowAngle", g_throwAngle, path), 0, 45);
    g_engineFails    = on("Options", "EngineWearOn", g_engineFails);
    g_killOthers     = on("Options", "KillOtherCarPassengers", g_killOthers);
    g_killPassengers = on("Options", "KillYourPassengers", g_killPassengers);
    g_spareStory     = on("Options", "SpareStoryCharacters", g_spareStory);
    g_advantage      = on("Experimental", "PlayerAdvantage", g_advantage);
    g_crashKillsEngine        = on("Options", "CrashKillsEngine", g_crashKillsEngine);
    g_crashKillsMissionEngine = on("Options", "CrashKillsMissionEngine", g_crashKillsMissionEngine);
    if (kDebugTools) {
        g_journal      = on("Debug", "CrashLog", g_journal);
        g_crashDisplay = on("Debug", "CrashDisplay", g_crashDisplay);
        g_carMarkers   = on("Debug", "CarMarkers", g_carMarkers);
        g_strongEngine = on("Debug", "IndestructibleEngine", g_strongEngine);
        g_tyreDisplay  = on("Debug", "TyreDisplay", g_tyreDisplay);
        g_wheelKeys    = on("Debug", "WheelKeys", g_wheelKeys);
    }
    bench::g_on      = on("Debug", "CrashTestMode", bench::g_on);
}

// Older ini: adds CarMarkers just under CrashDisplay.
#define CAR_MARKERS_OPTION \
    "; 1 = put a marker above every car the mod is following right now\n" \
    "; blue: your car, green: another car, orange: crash expected, grey: mission car, left as it is\n" \
    "CarMarkers=0\n"
void AddCarMarkersLine(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1 || strstr(text, "CarMarkers")) return;
    const char* at = strstr(text, "\nCrashDisplay");
    if (!at) return;
    const char* end = strchr(at + 1, '\n');
    std::string s = text;
    if (end) s.insert((size_t)(end + 1 - text), CAR_MARKERS_OPTION);
    else s += "\n" CAR_MARKERS_OPTION;
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(s.c_str(), f);
    fclose(f);
}

#define STUCK_WHEEL_OPTION \
    "; 1 = your car only: a front wheel stuck for 2 of the last 60 seconds while you accelerate gets a burst tyre (experimental, still being tested)\n" \
    "StuckWheelBurst=0\n"
#define EJECT_WHEEL_OPTION \
    "; 1 = instead of a burst tyre, the stuck wheel comes off and is thrown forward (needs StuckWheelBurst=1) (experimental, still being tested)\n" \
    "StuckWheelEject=0\n"
#define THROW_ANGLE_OPTION \
    "; angle at which a wheel is thrown, away from the car: 0 = straight along its path, up to 45 degrees\n" \
    "WheelThrowAngle=5\n"
#define STRONG_ENGINE_OPTION \
    "; 1 = the engine of your car cannot be damaged (the body, wheels and tyres still can)\n" \
    "IndestructibleEngine=0\n"
#define TYRE_DISPLAY_OPTION \
    "; 1 = show what each front tyre of your car does in a small window: its speed against the car's\n" \
    "; 100 % = it grips, well above = it spins, 0 % = it is locked (not the game's own friction value)\n" \
    "TyreDisplay=0\n"
#define WHEEL_KEYS_OPTION \
    "; 1 = numpad * throws the front left wheel of your car, numpad - the front right one\n" \
    "; (the other numpad keys stay free for CrashTestMode)\n" \
    "WheelKeys=1\n"
// Older ini: adds an option (its comment and its line) just under another one.
void AddOptionUnder(const char* path, const char* key, const char* under, const char* option) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1 || strstr(text, key)) return;
    const char* at = strstr(text, (std::string("\n") + under + "=").c_str());
    if (!at) return;
    const char* end = strchr(at + 1, '\n');
    std::string s = text;
    if (end) s.insert((size_t)(end + 1 - text), option);
    else s += std::string("\n") + option;
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(s.c_str(), f);
    fclose(f);
}

// Older ini: the sentence about stuck wheels, whose times have changed since.
void RenewStuckWheelNote(const char* path) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    if (n >= sizeof(text) - 1) return;
    std::string s = text;
    const std::string now = STUCK_WHEEL_OPTION, note = now.substr(0, now.find('\n'));
    const size_t at = s.find("; 1 = your car only: a"), end = at == std::string::npos ? at : s.find('\n', at);
    if (end == std::string::npos) return;
    const std::string old = s.substr(at, end - at);
    if (old == note || old.find("gets a burst tyre") == std::string::npos) return;
    s.replace(at, end - at, note);
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(s.c_str(), f);
    fclose(f);
}

// Older ini: a sentence that is no longer true.
void ReplaceNote(const char* path, const char* old, const char* now) {
    static char text[16384];
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    const char* at = strstr(text, old);
    if (n >= sizeof(text) - 1 || !at) return;
    std::string s = text;
    s.replace((size_t)(at - text), strlen(old), now);
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    fputs(s.c_str(), f);
    fclose(f);
}

#define PLANNED_NOTE \
    "; Planned for a future version: crashes between cars worked out from the mass of each car, instead of the relative speed shared half each."
#define EBS_NOTE \
    "; EBS (equivalent barrier speed): a crash between two cars does the same damage to each car as hitting a wall at half their relative speed. That wall speed is the EBS.\n" \
    "; Example: hitting a wall at 100 km/h = hitting a parked car at 200 km/h, or a head-on crash with both cars at 100 km/h."
#define EBS_USE "; Body damage, deaths and engine killed by a crash use the EBS. Only the speed into the surface counts."
#define MOD_TITLE_NOTE \
    "; RSC Rework (Relative Speed Crumple): Improved crashes & deformation - Beta 1\n; 1 = on, 0 = off"
void LoadOptions() {
    char (&path)[MAX_PATH] = g_optionsPath;
    if (!path[0] && !PluginFile("RelativeSpeedCrumpleRework.ini", path)) return;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") == 0 && f) fclose(f);
    else if (fopen_s(&f, path, "w") == 0 && f) {
        fputs(MOD_TITLE_NOTE "\n"
              "; This is a BETA: expect bugs.\n"
              "; This file is read when the game starts: restart the game after a change.\n"
              "; Known issues and limits:\n"
              "; - a car you jump out of while it is moving may not deform\n"
              "; - made for game build 1.0.2.1 only\n"
              "; - many options have not been fully tested in game\n"
              EBS_NOTE "\n" EBS_USE "\n"
              PLANNED_NOTE "\n"
              "[Options]\n"
              "; 0 = mission vehicles are left alone, 1 = the mod affects them too (missions include races)\n"
              "IncludeMissionVehicles=0\n"
              STRONGER_PARTS_NOTE
              "StrongerParts=1\n"
              "; 1 = wheels can bend and break off\n"
              "WheelsCanBreak=1\n"
              "; the engine wears down under 75 % health\n"
              "EngineWearOn=1\n"
              "; 1 = the people in other cars die in crashes above 60 km/h of EBS (0 = they never do)\n"
              "KillOtherCarPassengers=1\n"
              "; 1 = the passengers of your car can die too\n"
              "KillYourPassengers=0\n"
              "; Jason, Lucia and mission characters do not die (0 = hardcore mode). If KillYourPassengers=0, this has no effect in your car: nobody dies there anyway. It still protects them in other cars\n"
              "SpareStoryCharacters=1\n"
              "; 1 = a crash above 100 km/h of EBS kills the engine (your car and the others)\n"
              "CrashKillsEngine=0\n"
              "; 1 = the engine also breaks on mission vehicles (if CrashKillsEngine=1)\n"
              "CrashKillsMissionEngine=0\n"
              "[Experimental]\n"
              "; your car: damage multiplier halved (experimental, still being tested)\n"
              "PlayerAdvantage=0\n"
              STUCK_WHEEL_OPTION
              EJECT_WHEEL_OPTION
#if CRUMPLE_DEBUG_TOOLS
              THROW_ANGLE_OPTION
#endif
              "[Debug]\n"
#if CRUMPLE_DEBUG_TOOLS
              "; 1 = write every crash to RelativeSpeedCrumpleRework.log, with its direction (the mod's and the game's)\n"
              "CrashLog=0\n"
              CRASH_DISPLAY_OPTION
              CAR_MARKERS_OPTION
              STRONG_ENGINE_OPTION
              TYRE_DISPLAY_OPTION
              WHEEL_KEYS_OPTION "\n"
#endif
              CRASH_TEST_OPTION, f);
        fclose(f);
    }
    MoveToExperimental(path);
    AddKillOthersLine(path);
    RenamePartsOption(path);
    AddTopLine(path, "Planned for a future version", PLANNED_NOTE);
    ReplaceNote(path, "; - only the 20 closest cars are handled\n", "");   // not an issue: an optimisation
    AddTopLine(path, "Known issues", "; Known issues and limits:\n; - a car you jump out of while it is moving may not deform\n; - made for game build 1.0.2.1 only\n; - many options have not been fully tested in game");
    ReplaceNote(path, "; Save this file while the game runs: changes are read within 5 seconds.\n; (PartsBreakOff and WheelsCanBreak set to 0 only count for cars the mod has not touched yet)", "; This file is read when the game starts: restart the game after a change.");
    AddTopLine(path, "read when the game starts", "; This file is read when the game starts: restart the game after a change.");
    ReplaceNote(path, "; RelativeSpeedCrumpleRework: 1 = on, 0 = off", MOD_TITLE_NOTE);
    ReplaceNote(path, "; RelativeSpeedCrumpleRework is in BETA: expect bugs.", "; This is a BETA: expect bugs.");
    AddTopLine(path, "BETA", "; This is a BETA: expect bugs.");
    if (GetPrivateProfileIntA("Experimental", "PlayerAdvantage", 7, path) == 7)
        WritePrivateProfileStringA("Experimental", "PlayerAdvantage", "0", path);
    for (const char* key : {"KillYourPassengers", "IncludeMissionVehicles"})      // older ini: add the line
        if (GetPrivateProfileIntA("Options", key, 7, path) == 7)
            WritePrivateProfileStringA("Options", key, "0", path);
    if (GetPrivateProfileIntA("Options", "StrongerParts", 7, path) == 7)
        WritePrivateProfileStringA("Options", "StrongerParts", "1", path);
    if (GetPrivateProfileIntA("Options", "WheelsCanBreak", 7, path) == 7)
        WritePrivateProfileStringA("Options", "WheelsCanBreak", "1", path);
    if (GetPrivateProfileIntA("Options", "CrashKillsEngine", 7, path) == 7)
        WritePrivateProfileStringA("Options", "CrashKillsEngine", "0", path);
    if (GetPrivateProfileIntA("Options", "CrashKillsMissionEngine", 7, path) == 7)
        WritePrivateProfileStringA("Options", "CrashKillsMissionEngine", "0", path);
    if (kDebugTools) {
        if (GetPrivateProfileIntA("Debug", "CrashLog", 7, path) == 7)            // older ini: add the section
            WritePrivateProfileStringA("Debug", "CrashLog", "0", path);
        AddCrashDisplayLine(path);
        AddCarMarkersLine(path);
        AddOptionUnder(path, "IndestructibleEngine", "CarMarkers", STRONG_ENGINE_OPTION);
        AddOptionUnder(path, "TyreDisplay", "IndestructibleEngine", TYRE_DISPLAY_OPTION);
        AddOptionUnder(path, "WheelKeys", "TyreDisplay", WHEEL_KEYS_OPTION);
    }
    RenameCrashTestOption(path);
    AddSpawnedCarNote(path);
    CompleteNote(path, "1 = the mod affects them too", " (missions include races)");
    AddDefaults(path);
    for (const char* key : {"IncludeMissionVehicles", "StrongerParts", "WheelsCanBreak"}) MoveAboveEngineWear(path, key);
    AddOptionUnder(path, "StuckWheelBurst", "PlayerAdvantage", STUCK_WHEEL_OPTION);
    RenewStuckWheelNote(path);
    ReplaceNote(path, "a crash above 150 km/h of relative speed kills the engine", "a crash above 100 km/h of EBS kills the engine");
    for (const char* old : {"; Deaths and engine: the full relative speed (two cars head-on at 50 km/h each = 100 km/h).", "; Engine killed by a crash: the same wall speed. Deaths: the full relative speed (two cars head-on at 50 km/h each = 100 km/h).", "; Deaths and engine killed by a crash: the same wall speed (two cars head-on at 60 km/h each = 60 km/h).", "; This speed is called delta. Deaths and engine killed by a crash use it too (two cars head-on at 60 km/h each = delta 60)."})
        ReplaceNote(path, old, "; This speed is the EBS (equivalent barrier speed). Deaths and engine killed by a crash use it too (two cars head-on at 60 km/h each = EBS 60).");
    ReplaceNote(path, "; Body damage: each car takes a wall at half the RELATIVE speeds, counting only the speed into the surface.", EBS_NOTE);
    ReplaceNote(path, "; This speed is the EBS (equivalent barrier speed). Deaths and engine killed by a crash use it too (two cars head-on at 60 km/h each = EBS 60).", EBS_USE);
    AddTopLine(path, "a crash between two cars does the same damage", EBS_NOTE "\n" EBS_USE);
    ReplaceNote(path, "die in crashes above about 100 km/h of relative speed", "die in crashes above 60 km/h of EBS");
    ReplaceNote(path, "above 60 km/h of wall speed", "above 60 km/h of EBS");
    ReplaceNote(path, "above 100 km/h of wall speed", "above 100 km/h of EBS");
    ReplaceNote(path, "above 60 km/h of delta", "above 60 km/h of EBS");
    ReplaceNote(path, "above 100 km/h of delta", "above 100 km/h of EBS");
    AddOptionUnder(path, "StuckWheelEject", "StuckWheelBurst", EJECT_WHEEL_OPTION);
    if (kDebugTools) AddOptionUnder(path, "WheelThrowAngle", "StuckWheelEject", THROW_ANGLE_OPTION);
    ReplaceNote(path, "(needs StuckWheelBurst=1)\n", "(needs StuckWheelBurst=1) (experimental, still being tested)\n");
    ReplaceNote(path, "; default: 1\nStuckWheelBurst", "; default: 0\nStuckWheelBurst");
    ReplaceNote(path, "; default: 1\nStuckWheelEject", "; default: 0\nStuckWheelEject");
    ReplaceNote(path, "do not die (0 = hardcore mode)\n", "do not die (0 = hardcore mode). If KillYourPassengers=0, this has no effect in your car: nobody dies there anyway. It still protects them in other cars\n");
    ReplaceNote(path, "damage multiplier halved (not tested yet)", "damage multiplier halved (experimental, still being tested)");
    SpaceOptions(path);
    ReadOptions();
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

// CrashDisplay: the last crashes, newest at the bottom, each with its direction on a second row
// (written up to half a second later, see WatchDirections). The drawing runs on another thread,
// hence the lock.
constexpr int kShownCrashes = 8;
struct Shown { unsigned id = 0; char crash[96] = {}, direction[200] = {}; };
Shown   g_shown[kShownCrashes];
int     g_shownCount = 0;
SRWLOCK g_shownLock = SRWLOCK_INIT;

unsigned ShowCrash(const char* line) {                   // returns the id ShowDirection needs
    static unsigned last = 0;
    AcquireSRWLockExclusive(&g_shownLock);
    if (g_shownCount == kShownCrashes) memmove(&g_shown[0], &g_shown[1], sizeof(g_shown) - sizeof(g_shown[0]));
    else g_shownCount++;
    Shown& s = g_shown[g_shownCount - 1];
    s = Shown{};
    s.id = ++last;
    strcpy_s(s.crash, line);
    ReleaseSRWLockExclusive(&g_shownLock);
    return last;
}
void ShowDirection(unsigned id, const char* line) {
    AcquireSRWLockExclusive(&g_shownLock);
    for (int i = 0; i < g_shownCount; i++) if (g_shown[i].id == id) strcpy_s(g_shown[i].direction, line);
    ReleaseSRWLockExclusive(&g_shownLock);
}

// CarMarkers: filled by the script thread every frame (UpdateMarkers), drawn by the overlay's.
enum class Mark : uint8_t { Mine, Other, Crash, LeftAlone };
struct Marker { float x = 0.f, y = 0.f; Mark kind = Mark::Other; };   // x, y: 0..1 of the screen
Marker    g_markers[32];
int       g_markerCount = 0;
ULONGLONG g_markersAt = 0;
SRWLOCK   g_markerLock = SRWLOCK_INIT;

void DrawMarkers(const vise_draw_api_v1* d) {
    if (!g_carMarkers.load() || !d || !d->draw_rect) return;
    Marker m[32];
    AcquireSRWLockShared(&g_markerLock);
    const int n = GetTickCount64() - g_markersAt < 250 ? g_markerCount : 0;   // none left behind in a pause
    memcpy(m, g_markers, sizeof(m));
    ReleaseSRWLockShared(&g_markerLock);
    static constexpr float kColour[][3] = {{0.3f, 0.65f, 1.f}, {0.2f, 1.f, 0.35f}, {1.f, 0.55f, 0.1f}, {0.65f, 0.65f, 0.65f}};
    const float size = d->viewport_height / 1080.f * 14.f;
    for (int i = 0; i < n; i++) {                          // an arrow pointing down at the car
        const float x = m[i].x * d->viewport_width, y = m[i].y * d->viewport_height;
        const float* c = kColour[(int)m[i].kind];
        auto arrow = [&](float grow, float r, float g, float b) {
            const float half = size * 0.3f + grow, head = size + grow * 2.f, tip = y + grow * 1.5f;
            d->draw_rect(d->ctx, x - half, y - size * 2.6f - grow, half * 2.f, size * 1.7f + grow, r, g, b, 1.f, 0.f);   // shaft
            for (float up = 0.f; up < head; up += 1.f)     // head, filled line by line
                d->draw_rect(d->ctx, x - up, tip - up - 1.f, up * 2.f + 1.f, 1.5f, r, g, b, 1.f, 0.f);
        };
        arrow(size * 0.14f, 0.f, 0.f, 0.f);                // black edge, to stand out on any background
        arrow(0.f, c[0], c[1], c[2]);
    }
}

// TyreDisplay (debug): the wheels of your car seen from above, front at the top. Filled in by WatchWheels.
struct TyreView { bool has = false, burst = false, gone = false; float wheel = 0.f, left = -1.f;   // left: s stuck before it bursts, -1 = no countdown
    wheels::Grip grip = wheels::Grip::Stopped; };
struct TyresView { TyreView t[wheels::kMax]; bool ejects = false; float speed = 0.f; bool learned = false; ULONGLONG at = 0; };
TyresView g_tyres;
SRWLOCK g_tyresLock = SRWLOCK_INIT;

void DrawTyres(const vise_draw_api_v1* d) {
    if (!d || !d->draw_text || !d->draw_rect) return;
    AcquireSRWLockShared(&g_tyresLock);
    const TyresView v = g_tyres;
    ReleaseSRWLockShared(&g_tyresLock);
    if (!v.at || GetTickCount64() - v.at > 500) return;      // off, on foot, or not a car
    const float w = 150.f, h = 86.f, gap = 8.f, width = 2 * w + 3 * gap;
    const float x = d->viewport_width - width - 20.f, y = d->viewport_height * 0.3f;
    int rows = 0;
    for (int i = 0; i < wheels::kMax; i += 2) if (v.t[i].has || v.t[i + 1].has) rows++;
    auto text = [&](float tx, float ty, const char* s, float size, float r, float g, float b) {
        d->draw_text(d->ctx, tx, ty, vise_str_view_t{s, strlen(s)}, size, r, g, b, 1.f, VISE_TEXT_ALIGN_CENTER);
    };
    d->draw_rect(d->ctx, x, y, width, 34.f + rows * (h + gap), 0.f, 0.f, 0.f, 0.6f, 6.f);
    char s[64];
    snprintf(s, sizeof(s), v.learned ? "tyres - car %.0f km/h" : "tyres - car %.0f km/h (measuring wheels)", v.speed * 3.6f);
    text(x + width * 0.5f, y + 8.f, s, 1.f, 1.f, 0.8f, 0.3f);
    int row = 0;
    for (int i = 0; i < wheels::kMax; i += 2) {
        if (!v.t[i].has && !v.t[i + 1].has) continue;
        for (int side = 0; side < 2; side++) {
            const TyreView& t = v.t[i + side];
            if (!t.has) continue;
            if (t.gone) {
                d->draw_rect(d->ctx, x + gap + side * (w + gap), y + 34.f + row * (h + gap), w, h, 0.5f, 0.5f, 0.5f, 0.12f, 6.f);
                text(x + gap + side * (w + gap) + w * 0.5f, y + 34.f + row * (h + gap) + 32.f, "wheel gone", 1.f, 0.6f, 0.6f, 0.6f);
                continue;
            }
            const char* what = "stopped"; float r = 0.7f, g = 0.7f, b = 0.7f;
            switch (t.grip) {
                case wheels::Grip::Stopped: break;
                case wheels::Grip::Air:    what = "in the air"; r = 0.5f; g = 0.75f; b = 1.f; break;
                case wheels::Grip::Grips:  what = "grips";  r = 0.4f; g = 1.f;   b = 0.4f; break;
                case wheels::Grip::Slides: what = "slides"; r = 1.f;  g = 0.9f;  b = 0.3f; break;
                case wheels::Grip::Spins:  what = "spins";  r = 1.f;  g = 0.6f;  b = 0.2f; break;
                case wheels::Grip::Locked: what = "LOCKED"; r = 1.f;  g = 0.3f;  b = 0.3f; break;
            }
            const float bx = x + gap + side * (w + gap), by = y + 34.f + row * (h + gap), mid = bx + w * 0.5f;
            d->draw_rect(d->ctx, bx, by, w, h, r, g, b, 0.18f, 6.f);
            if (v.speed > 5.f / 3.6f && t.grip != wheels::Grip::Air) snprintf(s, sizeof(s), "%.0f %%  %s", t.wheel / v.speed * 100.f, what);
            else snprintf(s, sizeof(s), "%s", what);
            text(mid, by + 8.f, s, 1.1f, r, g, b);
            snprintf(s, sizeof(s), t.burst ? "%.0f km/h, burst" : "%.0f km/h", t.wheel * 3.6f);
            text(mid, by + 34.f, s, 0.9f, 0.85f, 0.85f, 0.85f);
            if (t.left >= 0.f) {                             // grey, then orange once it counts, red for the last second
                const bool counts = t.left < wheels::kStuckTime - 0.05f, soon = t.left < 1.f;
                snprintf(s, sizeof(s), v.ejects ? "comes off in %.1f s" : "bursts in %.1f s", t.left);
                text(mid, by + 58.f, s, 0.9f, counts ? 1.f : 0.7f, soon ? 0.3f : counts ? 0.6f : 0.7f, soon ? 0.3f : counts ? 0.2f : 0.7f);
            }
        }
        row++;
    }
}

void VISE_CALL DrawCrashes(void*, const vise_draw_api_v1* d) {
    bench::Draw(d);
    DrawTyres(d);
    DrawMarkers(d);
    if (!g_crashDisplay.load() || !d || !d->draw_text || !d->draw_rect) return;
    Shown lines[kShownCrashes];
    AcquireSRWLockShared(&g_shownLock);
    const int n = g_shownCount;
    memcpy(lines, g_shown, sizeof(lines));
    ReleaseSRWLockShared(&g_shownLock);
    const float x = 20.f, y = 20.f, row = 24.f;
    auto text = [&](int i, const char* t, float r, float g, float b) {
        d->draw_text(d->ctx, x + 12.f, y + 8.f + row * i, vise_str_view_t{t, strlen(t)}, 1.f, r, g, b, 1.f, VISE_TEXT_ALIGN_LEFT);
    };
    d->draw_rect(d->ctx, x, y, 700.f, 16.f + row * (1 + (n ? 2 * n : 1)), 0.f, 0.f, 0.f, 0.6f, 6.f);
    text(0, "RelativeSpeedCrumpleRework - last crashes", 1.f, 0.8f, 0.3f);
    if (!n) text(1, "no crash yet", 0.7f, 0.7f, 0.7f);
    for (int i = 0; i < n; i++) {
        const bool newest = i == n - 1;
        const float light = newest ? 1.f : 0.75f;
        text(1 + 2 * i, lines[i].crash, light, light, light);
        text(2 + 2 * i, lines[i].direction, 0.55f * light, 0.8f * light, light);   // bluish
    }
}

// Separate log: RelativeSpeedCrumpleRework.log, next to the .asi in Plugins.
unsigned CrashLog(bool mine, float speedMs, float wallMs, float mult, int dead) {
    static char path[MAX_PATH] = "";
    unsigned shown = 0;                                  // its id in the window
    if (!g_journal && !g_crashDisplay) return shown;
    SYSTEMTIME t; GetLocalTime(&t);
    char line[96];
    sprintf_s(line, "%02u:%02u:%02u | %s | relative %.0f km/h | EBS %.0f km/h | damage x%.1f | deaths: %d",
              t.wHour, t.wMinute, t.wSecond, mine ? "your car" : "other   ", speedMs * 3.6f, wallMs * 3.6f, mult, dead);
    if (g_crashDisplay) shown = ShowCrash(line);
    if (!g_journal) return shown;
    if (!path[0] && !PluginFile("RelativeSpeedCrumpleRework.log", path)) return shown;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "a") != 0 || !f) return shown;
    fprintf(f, "%s\n", line);
    fclose(f);
    TrimLog(path);
    return shown;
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

void WheelLog(const char* fmt, ...);
Native N_MASS {"ENTITY::_GET_ENTITY_MASS", 0xA558E927B96DD88Cull};

struct RayHit { bool hit = false; V3 pos, normal; Handle entity; };
// flags: 1 = map, 16 = objects. False if the game could not look.
bool Ray(const V3& a, const V3& b, int flags, const Handle& ignore, RayHit& out) {
    out = RayHit{};
    vise_native_ctx_v1 c;
    if (!Call(N_PROBE, {PackXY(a.x, a.y), AsF(a.z), PackXY(b.x, b.y), AsF(b.z), (uint64_t)flags, ignore.lo, ignore.hi, 7}, c)) return false;   // 7 = default options
    const int32_t probe = (int32_t)c.returns[0];
    if (probe == 0) return false;
    int32_t hit = 0;
    alignas(16) float pos[4] = {}, normal[4] = {};
    alignas(16) uint64_t entity[2] = {};
    if (!Call(N_PROBE_RESULT, {(uint64_t)(uint32_t)probe, (uint64_t)(uintptr_t)&hit, (uint64_t)(uintptr_t)pos,
                               (uint64_t)(uintptr_t)normal, (uint64_t)(uintptr_t)entity, 0}, c)) return false;
    if ((int32_t)c.returns[0] != 2) return false;                  // 2 = result ready
    out.hit = hit != 0;
    out.pos = V3{pos[0], pos[1], pos[2]}; out.normal = V3{normal[0], normal[1], normal[2]};
    out.entity = Handle{entity[0], entity[1]};
    return true;
}
// Mass in kg of what a ray met, 0 = the map, or unknown.
float MassOf(const Handle& h) {
    vise_native_ctx_v1 c;
    if (!h.valid() || !Call(N_MASS, {h.lo, h.hi}, c)) return 0.f;
    const float mass = RFloat(c);
    return std::isfinite(mass) && mass > 0.f ? mass : 0.f;
}

struct LightAhead { float speed = -1.f, into = 0.f, mass = 0.f, away = 1e9f; V3 surface; };   // speed < 0 = none

// Returns the speed (m/s) towards what lies ahead, 0 if the way is clear, -1 if it could not look.
// away: metres from the middle of the car to the closest hit. surface: its direction.
// light: a cone or the like on the way, looked through and given apart. low >= 0 (your car): also
// look for those near the ground, at places that change with low.
float SpeedIntoObstacle(const Handle& car, const V3& p, const V3& v, float& away, V3& surface, LightAhead& light, int low) {
    away = 1e9f;
    const float speed = std::sqrt(Dot(v, v));
    const float flat = std::sqrt(v.x * v.x + v.y * v.y);
    if (flat < 1.f) return -1.f;                                   // falling straight down
    const float reach = speed * 0.6f + 3.f;                        // about 0.6 s ahead
    const V3 dir{v.x / speed, v.y / speed, v.z / speed};
    float best = 0.f;
    auto Into = [&](const RayHit& r) { const float f = std::fabs(Dot(v, r.normal)); return !std::isfinite(f) ? 0.f : f < speed ? f : speed; };
    auto Away = [&](const RayHit& r) { const V3 to = Sub(r.pos, p); const float d = std::sqrt(Dot(to, to)); return std::isfinite(d) ? d : 1e9f; };
    auto Light = [&](const RayHit& r, float mass) {
        const float into = Into(r), s = impact::LightObject(into, mass), d = Away(r);
        if (s > light.speed) { light.speed = s; light.into = into; light.mass = mass; light.surface = r.normal; }
        if (d < light.away) light.away = d;
    };
    for (int side = -1; side <= 1; side++) {
        V3 a{p.x - v.y / flat * 0.9f * side, p.y + v.x / flat * 0.9f * side, p.z};
        const V3 b{a.x + dir.x * reach, a.y + dir.y * reach, a.z + dir.z * reach};
        Handle ignore = car;
        for (int through = 0; through < 3; through++) {            // look behind up to two light objects
            RayHit r;                                              // cars are handled by the relative speed
            if (!Ray(a, b, 1 | 16, ignore, r)) return -1.f;
            if (!r.hit) break;
            const float mass = MassOf(r.entity);
            if (impact::IsLight(mass)) { Light(r, mass); a = r.pos; ignore = r.entity; continue; }
            const float d = Away(r), into = Into(r);
            if (d < away) away = d;
            if (into > best) { best = into; surface = r.normal; }
            break;
        }
    }
    for (int i = 0; low >= 0 && i < 3; i++) {
        const float side = -0.9f + 0.225f * (float)(i * 3 + low % 3);
        const V3 a{p.x - v.y / flat * side, p.y + v.x / flat * side, p.z - 0.25f};
        const V3 b{a.x + dir.x * reach, a.y + dir.y * reach, a.z + dir.z * reach};
        RayHit r;
        if (!Ray(a, b, 16, car, r) || !r.hit) continue;
        const float mass = MassOf(r.entity);
        if (impact::IsLight(mass)) Light(r, mass);
    }
    return best;
}

// ---------------------------------------- the game's own crash direction (log only) --
// ENTITY::GET_COLLISION_NORMAL_OF_LAST_HIT_FOR_ENTITY(handle16) -> vector. Never tried in game before:
// it is only written to the log, next to the mod's direction. VISE's lists have held wrong hashes, so
// the hash is first looked for in the code of the game's handler; if it is not there, no call is made.
const Native N_HIT_NORMAL{"ENTITY::GET_COLLISION_NORMAL_OF_LAST_HIT_FOR_ENTITY", 0xC4BEC4FE44FB40C6ull};
constexpr uintptr_t kRvaHitNormal = 0x3C09060;
enum class HitNormal { Unchecked, Ok, HashNotFound, CallFailed };
HitNormal g_hitNormal = HitNormal::Unchecked;

bool ReadHitNormal(const Handle& h, float (&out)[3]) {
    if (g_hitNormal == HitNormal::Unchecked) {
        uint8_t code[0x90];                                    // the handler, up to the next one
        bool found = false;
        if (g_base && ReadBlock(g_base + kRvaHitNormal, code, sizeof(code)))
            for (size_t i = 0; i + 8 <= sizeof(code) && !found; i++) found = memcmp(code + i, &N_HIT_NORMAL.hash, 8) == 0;
        g_hitNormal = found ? HitNormal::Ok : HitNormal::HashNotFound;
        Log(found ? VISE_LOG_INFO : VISE_LOG_WARN, "RelativeSpeedCrumpleRework: hash of the game's crash direction %s",
            found ? "confirmed in the game's code" : "not found in the game's code; not used");
    }
    if (g_hitNormal != HitNormal::Ok) return false;
    vise_native_ctx_v1 c;
    if (bench::TRaw(N_HIT_NORMAL, {h.lo, h.hi}, c) != VISE_OK) {   // the rest of the mod goes on without it
        g_hitNormal = HitNormal::CallFailed;
        Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework: the game's crash direction could not be read; not used");
        return false;
    }
    memcpy(out, c.returns, sizeof(out));
    for (float v : out) if (!std::isfinite(v) || std::fabs(v) > 1000.f) return false;   // not a direction
    return true;
}

float Dot3(const float (&a)[3], const float (&b)[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

void DirectionLog(const Car& car) {
    const Direction& d = car.dir;
    char mod[64] = "none", game[96], both[96] = "", apart[32] = "";
    if (d.has) sprintf_s(mod, "%.2f %.2f %.2f", d.n[0], d.n[1], d.n[2]);
    const bool old = !d.fresh && d.hasBefore && Dot3(d.before, d.before) > 1e-6f;
    const float (&g)[3] = d.fresh ? d.game : d.before;
    if (g_hitNormal == HitNormal::HashNotFound) strcpy_s(game, "not used (hash not found in the game)");
    else if (g_hitNormal == HitNormal::CallFailed) strcpy_s(game, "not used (the call failed)");
    else if (d.fresh) sprintf_s(game, "%.2f %.2f %.2f (%+d ms%s)", g[0], g[1], g[2], (int)((long long)d.freshAt - (long long)d.crashAt), d.hasBefore ? "" : ", maybe an older crash");
    else if (old) sprintf_s(game, "%.2f %.2f %.2f (same as before the crash)", g[0], g[1], g[2]);
    else strcpy_s(game, "nothing");
    const float len = std::sqrt(Dot3(g, g)), mine = std::sqrt(Dot3(d.n, d.n));
    if (d.has && (d.fresh || old) && len > 0.01f && mine > 0.01f) {
        float cosine = std::fabs(Dot3(d.n, g)) / (len * mine); if (cosine > 1.f) cosine = 1.f;   // either way round
        sprintf_s(apart, " | %.0f deg apart", std::acos(cosine) * 57.29578f);
        sprintf_s(both, "%s | EBS: mod %.0f, game %.0f km/h", apart,
                  d.wallMs * 3.6f, std::fabs(Dot3(d.v, g)) / len * d.share * 3.6f);
    }
    if (d.shown) {
        char line[200];
        _snprintf_s(line, _TRUNCATE, "direction: mod %s | game %s%s", mod, game, apart);
        ShowDirection(d.shown, line);
    }
    static char path[MAX_PATH] = "";
    if (!g_journal || (!path[0] && !PluginFile("RelativeSpeedCrumpleRework.log", path))) return;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "a") != 0 || !f) return;
    fprintf(f, "         | %s | direction: mod %s | game %s%s\n", car.mine ? "your car" : "other   ", mod, game, both);
    fclose(f);
    TrimLog(path);
}

// Every frame, only with CrashLog=1 or CrashDisplay=1 and only for cars about to crash or that just did: the game may
// give its direction for a single frame. The first new answer is kept, the line is written then,
// or half a second after the crash if none came.
void WatchDirections() {
    if (!g_journal && !g_crashDisplay) return;
    const ULONGLONG now = GetTickCount64();
    for (Car& car : g_cars) {
        Direction& d = car.dir;
        if (!car.used || car.skip) continue;
        if (car.wall.lock <= 0.f && !d.crashAt) { d.watching = d.hasBefore = d.fresh = false; continue; }
        float g[3] = {};
        if (!d.fresh && ReadHitNormal(car.h, g)) {
            if (!d.watching && !d.crashAt) { memcpy(d.before, g, sizeof(g)); d.hasBefore = true; }
            else if (Dot3(g, g) > 1e-6f && !(d.hasBefore && memcmp(g, d.before, sizeof(g)) == 0)) {
                memcpy(d.game, g, sizeof(g)); d.fresh = true; d.freshAt = now;
            }
        }
        d.watching = true;
        if (d.crashAt && (d.fresh || now - d.crashAt > 500)) {
            DirectionLog(car);
            // what the game says now is the "before" of the next crash
            if (d.fresh) { memcpy(d.before, d.game, sizeof(d.before)); d.hasBefore = true; }
            d.fresh = false; d.crashAt = 0;
        }
    }
}

// CarMarkers: where the cars followed on the last pass are on the screen.
const Native N_TO_SCREEN{"GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD", 0x3374F13934AF2850ull};
void UpdateMarkers() {
    static bool failed = false;
    if (!g_carMarkers.load() || failed) return;
    Marker found[32];
    int n = 0;
    for (const Car& car : g_cars) {
        if (n == 32 || g_broken) break;
        V3 p;
        if (!car.used || !car.followed || !Bool(N_EXISTS, car.h) || !ReadV3(N_COORDS, car.h, 1, p)) continue;
        alignas(16) float x = 0.f, y = 0.f;
        vise_native_ctx_v1 c;
        if (bench::TRaw(N_TO_SCREEN, {PackXY(p.x, p.y), AsF(p.z + 1.6f), (uint64_t)(uintptr_t)&x, (uint64_t)(uintptr_t)&y}, c) != VISE_OK) {
            failed = true;                                     // only the markers stop
            Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework: screen positions cannot be read; no car markers");
            return;
        }
        if (!(c.returns[0] & 0xFF) || !std::isfinite(x) || !std::isfinite(y)) continue;   // off screen
        found[n].x = x; found[n].y = y;
        found[n++].kind = car.skip ? Mark::LeftAlone : car.wall.hold > 0.f ? Mark::Crash : car.mine ? Mark::Mine : Mark::Other;
    }
    AcquireSRWLockExclusive(&g_markerLock);
    memcpy(g_markers, found, sizeof(found));
    g_markerCount = n;
    g_markersAt = GetTickCount64();
    ReleaseSRWLockExclusive(&g_markerLock);
}

constexpr float kImminent = 0.2f;   // seconds before the crash from which the wall speed can only go up

void UpdateImpactSpeeds(float dt) {
    for (Car& car : g_cars) car.followed = false;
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
            car.peakSpeed = 0.f; car.hold = 0.f; car.hasV = false; car.wall.Reset();
            continue;
        }
        s.car = &car;
        s.fwdRead = 0;
        s.d2 = Dot(d, d);
        n++;
    }

    int kept = 0;
    for (int i = 0; i < n; i++) {
        Car& car = *g_snap[i].car;
        if (ReadV3(N_VELOCITY, car.h, (uint64_t)-1, g_snap[i].v)) { g_snap[kept++] = g_snap[i]; car.followed = true; }
        else { car.peakSpeed = 0.f; car.hold = 0.f; car.hasV = false; car.wall.Reset(); }
    }
    n = kept;

    static unsigned pass = 0;
    pass++;
    for (int i = 0; i < n && !g_broken; i++) {
        Car& car = *g_snap[i].car;
        float rel = -1.f;
        float wall = -1.f;                                    // wall speed of the coming crash (ImpactFormula.h)
        bool imminent = false;
        V3 side, sideV; float share = 1.f;                    // for the log: direction of that crash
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
            if (!Forward(g_snap[i]) || !Forward(g_snap[j])) continue;
            const impact::Vec2 w2d{w.x, w.y};
            const impact::Contact hit = impact::Predict({d.x, d.y}, w2d, {g_snap[i].fwd.x, g_snap[i].fwd.y},
                                                        {g_snap[j].fwd.x, g_snap[j].fwd.y});
            if (!hit.hit) continue;
            const float mine = impact::CarToCar(w2d, hit.normal);   // half of it for each car
            if (mine > wall) { wall = mine; side = V3{hit.normal.x, hit.normal.y, 0.f}; sideV = w; share = 0.5f; }
            if (hit.time < kImminent) imminent = true;
        }
        bool lightOnly = false;
        // walls and scenery: rays ahead of the player's car on every pass, and ahead of the other
        // cars in turn (one pass in four, about 7 times a second) to keep the cost down
        float alone = std::sqrt(Dot(g_snap[i].v, g_snap[i].v));
        if (alone > (car.mine ? 10.f : 30.f) / 3.6f && (car.mine || (pass + i) % 4 == 0)) {
            float away = 0.f;
            V3 surface;
            LightAhead light;
            const float into = SpeedIntoObstacle(car.h, g_snap[i].p, g_snap[i].v, away, surface, light, car.mine ? pass : -1);
            if (into > 0.f) {
                if (into > wall) { wall = into; side = surface; sideV = g_snap[i].v; share = 1.f; }                  // a wall gives nothing back: the full speed into it
                if ((away - impact::kHalfLength) / alone < kImminent) imminent = true;
            }
            // Only a cone or the like ahead: without this, the car's own speed would stay in use.
            if (into == 0.f && wall < 0.f && light.speed >= 0.f) {
                wall = light.speed; side = light.surface; sideV = g_snap[i].v; share = 1.f; lightOnly = true;
                if ((light.away - impact::kHalfLength) / alone < kImminent) imminent = true;
                static ULONGLONG told = 0;
                if (car.mine && GetTickCount64() - told > 2000) {
                    told = GetTickCount64();
                    WheelLog("light object ahead: %.0f kg, counted as %.0f km/h instead of %.0f", light.mass, light.speed * 3.6f, light.into * 3.6f);
                }
            }
            if (rel < 0.f && car.mine && alone > 60.f / 3.6f) {   // relative speed (log only): as before
                if (into > 0.f) rel = into;            // held like a car impact
                else if (into == 0.f) alone = 0.f;     // the way is clear
            }
        }
        car.wall.Update(wall, imminent, alone, dt);
        if (lightOnly && car.wall.speed == wall) car.wall.hold = impact::kLightHold;
        if (wall >= 0.f && car.wall.speed == wall) {           // this prediction is the one in use
            car.dir.has = true; car.dir.share = share;
            memcpy(car.dir.n, &side, sizeof(car.dir.n)); memcpy(car.dir.v, &sideV, sizeof(car.dir.v));
        } else if (car.wall.hold <= 0.f) car.dir.has = false;
        if (rel >= 0.f) {
            if (car.hold <= 0.f || rel > car.peakSpeed) car.peakSpeed = rel;
            car.hold = 0.7f;                                   // hold the value during the impact
        } else if (car.hold > 0.f) {
            car.hold -= dt;
        } else {
            float decayed = car.peakSpeed - 40.f * dt;
            car.peakSpeed = alone > decayed ? alone : decayed;
        }
        float want = StiffnessFor(car.own, FinalMult(car.wall.speed, car.mine));
        if (!car.skip && (car.applied < 0.f || std::fabs(want - car.applied) > car.applied * 0.05f)) SetScale(car, want);

        // a sudden change of velocity = a real crash (braking is much gentler)
        const V3 now = g_snap[i].v;
        V3 jump = Sub(now, V3{car.vx, car.vy, car.vz});
        bool hit = car.hasV && Dot(jump, jump) > 4.f * 4.f;
        car.vx = now.x; car.vy = now.y; car.vz = now.z; car.hasV = true;
        // With nothing predicted, the wall speed is just the car's own speed: then only a big shock counts,
        // not a hard landing or a kerb on the motorway.
        const bool crash = hit && (car.wall.hold > 0.f || Dot(jump, jump) > 10.f * 10.f);
        int dead = 0;
        if (car.koWait > 0.f) car.koWait -= dt;
        else if (crash && !car.skip && car.wall.speed > kDeathKmh / 3.6f && (car.mine ? g_killPassengers : g_killOthers)) {   // each side has its option
            dead = KnockOutOccupants(car.h, car.wall.speed); car.koWait = 5.f;
        }
        if (crash && g_crashKillsEngine && car.wall.speed > kEngineKmh / 3.6f &&
            !(car.mine && g_strongEngine) && (car.mine || !car.mission || g_crashKillsMissionEngine)) KillEngine(car);
        if (car.logWait > 0.f) car.logWait -= dt;
        else if (hit && !car.skip) { car.dir.shown = CrashLog(car.mine, car.peakSpeed, car.wall.speed, FinalMult(car.wall.speed, car.mine), dead); car.logWait = 1.f; car.dir.crashAt = GetTickCount64(); car.dir.wallMs = car.wall.speed; }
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
        Log(VISE_LOG_INFO, "RelativeSpeedCrumpleRework: settings: deformation x%.2f (your car) / x%.2f (others), parts break off %s, wheels can break %s, mission cars %s, engines fail below %.0f%% in %.1f min (%s)",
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
    Log(VISE_LOG_INFO, "RelativeSpeedCrumpleRework: submenu added to VISE Menu (Extensions & Custom Menus)");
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

// ------------------------------------------------- stuck wheel (your car only) --
// A front wheel stuck for 2 of the last 60 seconds, even in several goes, while you accelerate gets a burst
// tyre (StuckWheelBurst). Time spent in the air does not count, and no tyre bursts there.
// None of these calls was tried in game before: each hash is first looked for in the code of the
// game's own handler, and any failure stops only this feature. What it sees goes to the log.
struct Checked { Native n; uintptr_t rva; };
const Checked N_BONE_INDEX{{"ENTITY::GET_ENTITY_BONE_INDEX_BY_NAME",      0x3893EDB145357016ull}, 0x3C09B00};
const Checked N_BONE_ROT  {{"ENTITY::_GET_WORLD_ROTATION_OF_ENTITY_BONE", 0x8D09B8C0C54C5889ull}, 0x3C0CD60};
const Checked N_BONE_POS  {{"ENTITY::GET_WORLD_POSITION_OF_ENTITY_BONE",  0xCB97E35A7D305AF1ull}, 0x3C0CCF0};
const Checked N_CONTROL   {{"PAD::GET_CONTROL_NORMAL",                    0xACD84A9C13C36472ull}, 0x4BCA980};
const Checked N_HANDBRAKE {{"VEHICLE::_IS_VEHICLE_HANDBRAKE_ON",          0x2BDACD959D4223F0ull}, 0x4A8A160};
const Checked N_IS_BURST  {{"VEHICLE::IS_VEHICLE_TYRE_BURST",             0x0522993D57192214ull}, 0x4A8AAF0};
const Checked N_BURST     {{"VEHICLE::SET_VEHICLE_TYRE_BURST",            0x7EBEF0D1E7E88C8Dull}, 0x4A94C70};
const Native  N_ROTATION  {"ENTITY::GET_ENTITY_ROTATION", 0x3CD34B701F635079ull};   // radians, used by CockpitCam

const char* const kWheelBones[wheels::kMax] = {"wheel_lf", "wheel_rf", "wheel_lm1", "wheel_rm1", "wheel_lr", "wheel_rr"};
const char* const kWheelNames[wheels::kMax] = {"front left", "front right", "middle left", "middle right", "rear left", "rear right"};
enum class WheelState { Unchecked, On, Off };
WheelState g_wheelState = WheelState::Unchecked;

void WheelLog(const char* fmt, ...) {
    char line[480];
    va_list ap; va_start(ap, fmt);
    _vsnprintf_s(line, _TRUNCATE, fmt, ap);
    va_end(ap);
    Log(VISE_LOG_INFO, "RelativeSpeedCrumpleRework: wheels: %s", line);
    static char path[MAX_PATH] = "";
    if (!g_journal || (!path[0] && !PluginFile("RelativeSpeedCrumpleRework.log", path))) return;
    SYSTEMTIME t; GetLocalTime(&t);
    FILE* f = nullptr;
    if (fopen_s(&f, path, "a") != 0 || !f) return;
    fprintf(f, "%02u:%02u:%02u | wheels   | %s\n", t.wHour, t.wMinute, t.wSecond, line);
    fclose(f);
    TrimLog(path);
}
bool WheelCall(const Native& n, std::initializer_list<uint64_t> args, vise_native_ctx_v1& c) {
    if (g_wheelState == WheelState::Off) return false;
    if (bench::TRaw(n, args, c) == VISE_OK) return true;
    g_wheelState = WheelState::Off;
    WheelLog("off: %s could not be called", n.name);
    return false;
}
bool FunctionsFound(std::initializer_list<const Checked*> list) {
    for (const Checked* k : list) {
        uint8_t code[0x90];
        bool found = false;
        if (g_base && ReadBlock(g_base + k->rva, code, sizeof(code)))
            for (size_t i = 0; i + 8 <= sizeof(code) && !found; i++) found = memcmp(code + i, &k->n.hash, 8) == 0;
        if (!found) { WheelLog("hash of %s not found in the game's code, not used", k->n.name); return false; }
    }
    return true;
}
bool WheelFunctionsFound() { return FunctionsFound({&N_BONE_INDEX, &N_BONE_ROT, &N_BONE_POS, &N_CONTROL, &N_HANDBRAKE, &N_IS_BURST, &N_BURST}); }
constexpr uint32_t Joaat(const char* s) {                    // lower case, as the game does
    uint32_t h = 0;
    for (; *s; s++) { h += (uint8_t)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s); h += h << 10; h ^= h >> 6; }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}
bool ReadAngles(const Native& n, std::initializer_list<uint64_t> args, V3& v) {
    vise_native_ctx_v1 c;
    if (!WheelCall(n, args, c)) return false;
    memcpy(&v, c.returns, sizeof(v));
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Taking a wheel off: the game's "break this fragment at this bone". Never tried on a wheel before, so
// it is kept apart: if it cannot be used or takes nothing off, the tyre bursts instead.
const Checked N_BREAK_BONE {{"ENTITY::_BREAK_ENTITY_FRAGMENT_AT_BONE",        0x6794003CE830F2E7ull}, 0x3C05E80};
const Checked N_BONE_BROKEN{{"ENTITY::_IS_FRAGMENT_BONE_BROKEN",              0xD336C4798690C1D2ull}, 0x3C0EBB0};
const Checked N_BROKEN_OFF {{"VEHICLE::GET_VEHICLE_NUM_OF_BROKEN_OFF_PARTS",  0x0C94A506AA60A6C2ull}, 0x4A97CD0};
WheelState g_ejectState = WheelState::Unchecked;

bool EjectReady() {
    if (g_ejectState == WheelState::Unchecked)
        g_ejectState = FunctionsFound({&N_BREAK_BONE, &N_BONE_BROKEN, &N_BROKEN_OFF}) ? WheelState::On : WheelState::Off;
    return g_ejectState == WheelState::On;
}
bool EjectCall(const Checked& k, std::initializer_list<uint64_t> args, vise_native_ctx_v1& c) {
    if (!EjectReady()) return false;
    if (bench::TRaw(k.n, args, c) == VISE_OK) return true;
    g_ejectState = WheelState::Off;
    WheelLog("wheels cannot be taken off: %s could not be called", k.n.name);
    return false;
}
bool BoneBroken(const Handle& h, int32_t bone) {
    vise_native_ctx_v1 c;
    return EjectCall(N_BONE_BROKEN, {h.lo, h.hi, (uint64_t)(uint32_t)bone}, c) && (c.returns[0] & 0xFF);
}
int BrokenOffParts(const Handle& h) {
    vise_native_ctx_v1 c;
    return EjectCall(N_BROKEN_OFF, {h.lo, h.hi}, c) ? (int32_t)c.returns[0] : 0;
}

// Throwing the wheel that came off. The game does not say which object it became: the objects around
// are listed just before it comes off, and the new one closest to its place is taken to be the wheel.
// If none shows up in the game's list, rays through that place look for it. Any failure here only
// leaves the wheel where it falls. None of this was tried in game yet: the log tells how it went.
const Native N_SET_NEW    {"ITEMSETS::CREATE_ITEMSET",               0xCCDFF9A55E50E9F7ull};
const Native N_SET_FREE   {"ITEMSETS::DESTROY_ITEMSET",              0xEFAB646D8ED43960ull};
const Native N_SET_CLEAR  {"ITEMSETS::_CLEAR_ITEMSET",               0xF6411EB9DF5B40F1ull};
const Native N_SET_SIZE   {"ITEMSETS::GET_ITEMSET_SIZE",             0x539FE756AA0D1C8Aull};
const Native N_SET_ITEM   {"ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET",  0xF05489EDD8A5D1D3ull};
const Native N_ITEM_ENTITY{"MISC::_GET_ENTITY_FROM_ITEM",            0x2B1050F111FB3F50ull};
const Native N_NEAR_POINT {"ENTITY::_GET_ENTITIES_NEAR_POINT",       0xF9ACE1E1A64A83B4ull};
const Native N_IS_OBJECT  {"ENTITY::IS_ENTITY_AN_OBJECT",            0x5C8A0210F5D85AB9ull};
const Native N_SET_VEL    {"ENTITY::SET_ENTITY_VELOCITY",            0x91692E90E3664484ull};
// (object, mass, gravity, damping xyz, turning damping xyz, margin, most turning in rad/s, buoyancy), -1 = left as it is.
// The meaning of the last three comes from the older games, not checked in this one.
const Native N_OBJ_PHYSICS{"OBJECT::SET_OBJECT_PHYSICS_PARAMS",      0x218206F00920916Full};
const Native N_SET_SPIN   {"ENTITY::SET_ENTITY_ANGULAR_VELOCITY",    0x6C024422F1CAC1EAull};
const Native N_GET_SPIN   {"ENTITY::GET_ENTITY_ROTATION_VELOCITY",   0x9749C5EA51F1FB46ull};
const Native N_NO_HIT     {"ENTITY::SET_ENTITY_NO_COLLISION_ENTITY", 0x7DDC3C721FC840F9ull};

constexpr float kFindFor = 0.5f;                             // s, how long the wheel is looked for
struct Launch {
    bool   on = false, found = false;
    Handle car, wheel;
    int    which = 0;
    int32_t bone = -1;
    int    lost = 0;                                         // times it had to be found again
    uint64_t model = 0;
    V3     from, centre, carSpeed, out;                              // out: away from the car, on the wheel's side
    wheels::Throw speed{}, spin{};
    float  went = 0.f, turned = 0.f, most = 0.f, took = -1.f; // last speed and turning read, most turning, turning read just after it was first asked
    float  t = 0.f, sinceFound = 0.f;
    int    marks = 0;                                        // how many of kMarkAt are done
    struct { float speed = -1.f, turning = 0.f, gone = 0.f; } mark[3];   // seen then: m/s, rad/s, m from where it left
    uint64_t set = 0;
    std::vector<Handle> before;
};
Launch g_launch;
constexpr float kHold = 0.6f;                                // s, how long a thrown wheel is looked after
constexpr float kMarkAt[3] = {0.5f, 1.f, 2.f};               // s after the throw, only for the log
bool g_launchOff = false;

bool LaunchCall(const Native& n, std::initializer_list<uint64_t> args, vise_native_ctx_v1& c) {
    if (g_launchOff) return false;
    if (bench::TRaw(n, args, c) == VISE_OK) return true;
    g_launchOff = true;
    WheelLog("wheels that come off are not thrown: %s could not be called", n.name);
    return false;
}
void EndLaunch() {
    vise_native_ctx_v1 c;
    const Launch& l = g_launch;
    if (l.sinceFound > 0.f) {
        char then[160] = ""; int at = 0;
        for (int i = 0; i < l.marks; i++) {
            if (l.mark[i].speed < 0.f) at += snprintf(then + at, sizeof(then) - at, "; at %.1f s not seen", kMarkAt[i]);
            else at += snprintf(then + at, sizeof(then) - at, "; at %.1f s %.0f km/h, %.0f rad/s, %.0f m away", kMarkAt[i], l.mark[i].speed * 3.6f, l.mark[i].turning, l.mark[i].gone);
        }
        WheelLog("%s wheel thrown: car at %.0f km/h, wheel asked %.0f km/h at %d degrees and %.0f rad/s (turning: %.0f just after asking, %.0f at most a frame later; found again %d time(s))%s",
                 kWheelNames[l.which], Len(l.carSpeed) * 3.6f, Len(V3{l.speed.x, l.speed.y, l.speed.z}) * 3.6f, g_throwAngle,
                 Len(V3{l.spin.x, l.spin.y, l.spin.z}), l.took, l.most, l.lost, then);
    }
    if (g_launch.set) bench::TRaw(N_SET_FREE, {g_launch.set}, c);
    g_launch = Launch{};
}
bool ObjectsNear(const V3& p, float radius, std::vector<Handle>& out) {
    vise_native_ctx_v1 c;
    out.clear();
    if (!LaunchCall(N_SET_CLEAR, {g_launch.set}, c)) return false;
    if (!LaunchCall(N_NEAR_POINT, {PackXY(p.x, p.y), AsF(p.z), AsF(radius), g_launch.set, 3}, c)) return false;   // 3 = objects
    if (!LaunchCall(N_SET_SIZE, {g_launch.set}, c)) return false;
    const int n = (std::min)((int)(int32_t)c.returns[0], 1000);
    for (int i = 0; i < n; i++) {
        if (!LaunchCall(N_SET_ITEM, {(uint64_t)i, g_launch.set}, c)) return false;
        if (!c.returns[0]) continue;
        if (!LaunchCall(N_ITEM_ENTITY, {c.returns[0]}, c)) return false;
        const Handle h{c.returns[0], c.returns[1]};
        if (h.valid()) out.push_back(h);
    }
    return true;
}
// Just before the wheel comes off.
void StartLaunch(const Handle& car, int which, int32_t bone, const wheels::Mat& body, const wheels::Mat& seen, float radius) {
    EndLaunch();
    if (g_launchOff) return;
    Launch& l = g_launch;
    vise_native_ctx_v1 c;
    const float side = which % 2 == 0 ? -1.f : 1.f;          // even = left
    l.car = car; l.which = which; l.bone = bone;
    l.out = V3{body.m[0][0] * side, body.m[1][0] * side, body.m[2][0] * side};
    if (!ReadAngles(N_BONE_POS.n, {car.lo, car.hi, (uint64_t)(uint32_t)bone}, l.from) || !ReadV3(N_VELOCITY, car, (uint64_t)-1, l.carSpeed)
        || !ReadV3(N_COORDS, car, 1, l.centre)) return;
    l.speed = wheels::Thrown(l.carSpeed.x, l.carSpeed.y, l.carSpeed.z, l.out.x, l.out.y, (float)g_throwAngle);
    l.spin = wheels::Rolling(body, seen, l.speed, radius);
    if (!LaunchCall(N_SET_NEW, {1}, c) || !c.returns[0]) return;
    l.set = c.returns[0];
    // wide enough for everything the search can come across later
    l.on = ObjectsNear(l.from, 6.f + Len(l.carSpeed) * (kFindFor + 0.2f), l.before);
    if (!l.on) EndLaunch();
}
bool FindWheel() {
    Launch& l = g_launch;
    vise_native_ctx_v1 c;
    const bool again = l.sinceFound > 0.f;                   // already thrown, so further along
    const V3 way = again ? V3{l.speed.x * l.t, l.speed.y * l.t, l.speed.z * l.t}
                         : V3{l.carSpeed.x * l.t, l.carSpeed.y * l.t, l.carSpeed.z * l.t};   // it is between here and there
    const float length = Len(way);
    auto isNew = [&](const Handle& h) {
        return !(h == l.car) && std::find(l.before.begin(), l.before.end(), h) == l.before.end();
    };
    std::vector<Handle> now;
    if (!ObjectsNear(V3{l.from.x + way.x * 0.5f, l.from.y + way.y * 0.5f, l.from.z + way.z * 0.5f}, 3.f + length * 0.5f, now)) return false;
    // m; further away, it is something else. The wheel was within 0.1 m in all throws, and the pieces
    // taken from further (0.6 and 0.7 m) were other parts of the car (2026-12-27).
    float best = again ? 2.f + 0.15f * length : 0.35f;
    l.found = false;
    int fresh = 0;
    const char* how = "listed by the game";
    for (const Handle& h : now) {
        if (!isNew(h)) continue;
        fresh++;
        if (!LaunchCall(N_COORDS, {h.lo, h.hi, 1}, c)) return false;
        V3 p; memcpy(&p, c.returns, sizeof(p));
        // a piece can keep the car's own centre as its position (seen in game: 1.9 m from the wheel)
        auto away = [&](const V3& start) {
            const V3 d = Sub(p, start);
            float k = length > 0.01f ? (d.x * way.x + d.y * way.y + d.z * way.z) / (length * length) : 0.f;
            k = k < 0.f ? 0.f : k > 1.f ? 1.f : k;
            return Len(V3{d.x - way.x * k, d.y - way.y * k, d.z - way.z * k});
        };
        const float gap = (std::min)(away(l.from), away(l.centre));
        if (gap >= best) continue;
        if (again && (!LaunchCall(N_MODEL, {h.lo, h.hi}, c) || c.returns[0] != l.model)) continue;
        best = gap; l.wheel = h; l.found = true;
    }
    for (int i = 0; i < 4 && !l.found && !again; i++) {                // along the axle, then from above; still, then moving with the car
        const V3 p = i < 2 ? l.from : V3{l.from.x + way.x, l.from.y + way.y, l.from.z + way.z};
        const V3 d = i % 2 == 0 ? l.out : V3{0.f, 0.f, 1.f};
        const V3 a{p.x + d.x * 1.2f, p.y + d.y * 1.2f, p.z + d.z * 1.2f}, b{p.x - d.x * 0.3f, p.y - d.y * 0.3f, p.z - d.z * 0.3f};
        if (!LaunchCall(N_PROBE, {PackXY(a.x, a.y), AsF(a.z), PackXY(b.x, b.y), AsF(b.z), 16, l.car.lo, l.car.hi, 7}, c)) return false;
        const int32_t probe = (int32_t)c.returns[0];
        int32_t hit = 0;
        alignas(16) float pos[4] = {}, normal[4] = {};
        alignas(16) uint64_t entity[2] = {};
        if (!probe) continue;
        if (!LaunchCall(N_PROBE_RESULT, {(uint64_t)(uint32_t)probe, (uint64_t)(uintptr_t)&hit, (uint64_t)(uintptr_t)pos,
                                         (uint64_t)(uintptr_t)normal, (uint64_t)(uintptr_t)entity, 0}, c)) return false;
        const Handle h{entity[0], entity[1]};
        if ((int32_t)c.returns[0] != 2 || !hit || !h.valid() || !isNew(h)) continue;
        if (!LaunchCall(N_IS_OBJECT, {h.lo, h.hi}, c)) return false;
        if (c.returns[0] & 0xFF) { l.wheel = h; l.found = true; best = 0.f; how = "found by a ray"; }
    }
    if (l.found && !again) {
        l.model = LaunchCall(N_MODEL, {l.wheel.lo, l.wheel.hi}, c) ? c.returns[0] : 0;
        WheelLog("%s wheel, loose piece %s after %.2f s, %.1f m away (%d new object(s), model %016llX)", kWheelNames[l.which], how,
                 l.t, best, fresh, (unsigned long long)l.model);
    } else if (!l.found && !again && l.t > kFindFor) {
        WheelLog("%s wheel, loose piece not found, so not thrown (%zu object(s) before, %d new)", kWheelNames[l.which], l.before.size(), fresh);
        EndLaunch();
    }
    return l.found;
}
// The handle the game gives for such a piece only lasts a moment (seen in game, 2026-12-27: "does not
// exist" within a frame or two while the wheel is still there), so the wheel is found again when needed.
void ThrowWheel(float dt) {                                  // every frame
    Launch& l = g_launch;
    if (!l.on) return;
    vise_native_ctx_v1 c;
    if (g_launchOff || !Bool(N_EXISTS, l.car)) { EndLaunch(); return; }
    l.t += dt;
    if (l.sinceFound <= 0.f && !BoneBroken(l.car, l.bone)) { if (l.t > kFindFor) EndLaunch(); return; }   // still on the car
    auto look = [&](V3* where) {                             // what became of it since the last frame
        V3 v;
        if (LaunchCall(N_VELOCITY, {l.wheel.lo, l.wheel.hi, (uint64_t)-1}, c)) { memcpy(&v, c.returns, sizeof(v)); l.went = Len(v); }
        if (LaunchCall(N_GET_SPIN, {l.wheel.lo, l.wheel.hi}, c)) { memcpy(&v, c.returns, sizeof(v)); l.turned = Len(v); l.most = (std::max)(l.most, l.turned); }
        if (where && LaunchCall(N_COORDS, {l.wheel.lo, l.wheel.hi, 1}, c)) memcpy(where, c.returns, sizeof(V3));
    };
    const bool markNow = l.sinceFound > 0.f && l.marks < 3 && l.sinceFound >= kMarkAt[l.marks];
    if (l.sinceFound > kHold && !markNow) {                  // left alone; only looked up again for the log
        l.sinceFound += dt;
        if (l.marks >= 3) EndLaunch();
        return;
    }
    if (markNow) {
        auto& m = l.mark[l.marks++];
        if (Bool(N_EXISTS, l.wheel) || FindWheel()) {
            V3 where = l.from;
            look(&where);
            m.speed = l.went; m.turning = l.turned; m.gone = Len(Sub(where, l.from));
        }
        l.sinceFound += (std::max)(dt, 0.001f);
        return;
    }
    if (!l.found || !Bool(N_EXISTS, l.wheel)) {
        const bool held = l.sinceFound > 0.f;
        if (!FindWheel()) {                                  // may have ended the launch
            if (held && l.t > kFindFor) EndLaunch();
            return;
        }
        if (held) l.lost++;
    }
    const uint64_t a = l.wheel.lo, b = l.wheel.hi;
    if (l.sinceFound > 0.f) look(nullptr);
    LaunchCall(N_NO_HIT, {a, b, l.car.lo, l.car.hi, 1}, c);  // so that the car it just left does not stop it
    if (l.sinceFound < 0.1f) LaunchCall(N_SET_VEL, {a, b, PackXY(l.speed.x, l.speed.y), AsF(l.speed.z)}, c);
    // The game holds a loose piece at about one turn per second (6 rad/s in every log of 2026-12-27), and
    // brakes it far harder than the ground can: 206 rad/s down to 7 in a frame, 322 km/h to 172 in 0.3 s.
    // So the limit goes up and the braking (constant, with the speed, with its square) nearly goes away.
    static bool limitOff = false;
    if (!limitOff) {
        const float most = Len(V3{l.spin.x, l.spin.y, l.spin.z}) * 1.1f + 10.f;
        const uint64_t same = AsF(-1.f), little = PackXY(0.f, 0.1f), none = AsF(0.f);
        if (bench::TRaw(N_OBJ_PHYSICS, {a, b, same, same, little, none, little, none, same, AsF(most), same}, c) != VISE_OK) {
            limitOff = true;
            WheelLog("the turning limit of loose wheels could not be changed");
        }
    }
    if (l.sinceFound < 0.25f) LaunchCall(N_SET_SPIN, {a, b, PackXY(l.spin.x, l.spin.y), AsF(l.spin.z)}, c);
    if (l.took < 0.f && LaunchCall(N_GET_SPIN, {a, b}, c)) { V3 v; memcpy(&v, c.returns, sizeof(v)); l.took = Len(v); }
    l.sinceFound += (std::max)(dt, 0.001f);
    if (l.sinceFound <= kHold && l.t > 1.2f) EndLaunch();
}

// Is there ground (road, scenery, objects) within `reach` under this wheel? Under = towards the
// bottom of the car, so that it also works on slopes, and not when the car lies on its roof.
bool WheelTouches(const Handle& h, int32_t bone, const wheels::Mat& body, float reach) {
    V3 a;
    if (!ReadAngles(N_BONE_POS.n, {h.lo, h.hi, (uint64_t)(uint32_t)bone}, a)) return true;
    const V3 b{a.x - body.m[0][2] * reach, a.y - body.m[1][2] * reach, a.z - body.m[2][2] * reach};
    vise_native_ctx_v1 c;
    if (!Call(N_PROBE, {PackXY(a.x, a.y), AsF(a.z), PackXY(b.x, b.y), AsF(b.z), 1 | 16, h.lo, h.hi, 7}, c)) return true;
    const int32_t probe = (int32_t)c.returns[0];
    if (probe == 0) return true;                             // no answer: as before
    int32_t hit = 0;
    alignas(16) float pos[4] = {}, normal[4] = {};
    alignas(16) uint64_t entity[2] = {};
    if (!Call(N_PROBE_RESULT, {(uint64_t)(uint32_t)probe, (uint64_t)(uintptr_t)&hit, (uint64_t)(uintptr_t)pos,
                               (uint64_t)(uintptr_t)normal, (uint64_t)(uintptr_t)entity, 0}, c)) return true;
    return (int32_t)c.returns[0] != 2 || hit;                // 2 = result ready
}

// Numpad * = front left wheel, numpad - = front right one. The crash test keys are other numpad keys,
// and with Ctrl, Alt or Shift held the key is left to other mods.
void WheelKeysPressed(bool (&asked)[wheels::kFront]) {
    static bench::Key keys[wheels::kFront] = {{VK_MULTIPLY}, {VK_SUBTRACT}};
    int32_t menu = 0; g_host->is_menu_open(g_host->ctx, &menu);
    const bool listen = g_wheelKeys && !menu && bench::InFront() && !bench::Down(VK_CONTROL) && !bench::Down(VK_MENU) && !bench::Down(VK_SHIFT);
    for (int i = 0; i < wheels::kFront; i++) if (keys[i].Pressed(listen)) asked[i] = true;
}

void WatchWheels() {
    static bool byHand[wheels::kFront];                      // asked with a key, done as soon as it can be
    WheelKeysPressed(byHand);
    static wheels::Watch watch;
    static wheels::Slip slip;
    static Handle car;
    static int32_t bone[wheels::kMax];
    static int tries[wheels::kMax];
    static int count = 0;
    static bool degrees = false, reported = false;           // degrees: how the game gives the wheels' angles
    static float fastFor = 0.f;
    static bool gone[wheels::kMax];                          // taken off by the mod
    static int ejecting = -1, partsBefore = 0; // wheel being taken off, checked half a second later
    static ULONGLONG ejectAt = 0;
    static int asked = -1;                                   // tyre just burst, checked half a second later
    static ULONGLONG askedAt = 0;
    static LARGE_INTEGER freq{}, last{};
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    const float dt = last.QuadPart ? (float)((double)(t.QuadPart - last.QuadPart) / (double)freq.QuadPart) : 0.f;
    last = t;
    if ((!g_stuckBurst && !g_tyreDisplay && !g_wheelKeys) || g_wheelState == WheelState::Off || !g_mine.valid()) { watch.Forget(); byHand[0] = byHand[1] = false; return; }
    if (g_wheelState == WheelState::Unchecked) {
        g_wheelState = WheelFunctionsFound() ? WheelState::On : WheelState::Off;
        if (g_wheelState == WheelState::Off) return;
    }
    if (!Bool(N_EXISTS, g_mine)) { watch.Forget(); return; }
    vise_native_ctx_v1 c;
    const Handle h = g_mine;
    if (!(car == h)) {                                       // another car: find its wheels
        watch = wheels::Watch{}; slip = wheels::Slip{}; car = h; count = 0; reported = false; fastFor = 0.f; asked = ejecting = -1;
        for (int i = 0; i < wheels::kMax; i++) {
            tries[i] = 0; gone[i] = false;
            if (!WheelCall(N_BONE_INDEX.n, {h.lo, h.hi, Joaat(kWheelBones[i])}, c)) return;
            bone[i] = (int32_t)c.returns[0];
            if (bone[i] >= 0) count++;                       // the others only tell a car from a bike, once
            watch.w[i].has = bone[i] >= 0 && i < wheels::kFront;
        }
        if (count < 3) WheelLog("%d wheel(s) found on this vehicle, not watched", count);
    }
    if (count < 3) return;                                   // bike, boat, or unknown names

    if (!WheelCall(N_SPEED, {h.lo, h.hi}, c)) return;
    const float speed = RFloat(c);
    if (!std::isfinite(speed)) return;
    auto pedal = [&](const char* name) { return WheelCall(N_CONTROL.n, {0, Joaat(name)}, c) ? RFloat(c) : 0.f; };
    const float gas = pedal("INPUT_VEH_ACCELERATE"), brake = pedal("INPUT_VEH_BRAKE");
    const bool handbrake = WheelCall(N_HANDBRAKE.n, {h.lo, h.hi}, c) && (c.returns[0] & 0xFF);
    bool onPower = gas > 0.5f && brake < 0.1f && !handbrake;

    V3 a;
    if (!ReadAngles(N_ROTATION, {h.lo, h.hi, 2}, a)) return;
    const wheels::Mat body = wheels::FromAngles(a.x, a.y, a.z);
    V3 going;
    if (!ReadV3(N_VELOCITY, h, (uint64_t)-1, going)) return;
    const float along = going.x * body.m[0][1] + going.y * body.m[1][1] + going.z * body.m[2][1];   // m/s, forwards
    const bool straight = wheels::Straight(along, Len(going));
    onPower = onPower && straight;
    for (int i = 0; i < wheels::kMax; i++) {
        if (!watch.w[i].has) continue;
        if (!ReadAngles(N_BONE_ROT.n, {h.lo, h.hi, (uint64_t)(uint32_t)bone[i], 0, 2}, a)) return;
        if (!degrees && (std::fabs(a.x) > 7.f || std::fabs(a.y) > 7.f || std::fabs(a.z) > 7.f)) {
            degrees = true; watch.Forget(); return;          // more than a full turn in radians: these are degrees
        }
        const float k = degrees ? 1.f / wheels::kDeg : 1.f;
        watch.w[i].now = wheels::Seen(body, wheels::FromAngles(a.x * k, a.y * k, a.z * k));
    }
    static float sinceTouch = 0.f;
    sinceTouch += dt;
    if (sinceTouch >= wheels::kVerdict) {
        sinceTouch = 0.f;
        for (int i = 0; i < wheels::kFront; i++)
            if (watch.w[i].has) watch.w[i].touches = WheelTouches(h, bone[i], body, slip.s[i].Reach());
    }
    if (slip.Step(watch.w, std::fabs(along), brake < 0.1f && !handbrake && straight, dt) && g_tyreDisplay) {
        TyresView v;
        v.ejects = g_stuckEject && g_ejectState != WheelState::Off;
        v.speed = speed; v.at = GetTickCount64(); v.learned = true;
        for (int i = 0; i < wheels::kMax; i++) {
            if (gone[i]) { v.t[i].has = v.t[i].gone = true; continue; }
            if (!watch.w[i].has) continue;
            v.t[i].has = true;
            v.t[i].wheel = slip.s[i].Speed();
            v.t[i].grip = watch.w[i].touches ? wheels::Judge(v.t[i].wheel, std::fabs(along)) : wheels::Grip::Air;
            v.t[i].burst = WheelCall(N_IS_BURST.n, {h.lo, h.hi, (uint64_t)i, 0}, c) && (c.returns[0] & 0xFF);
            const bool rim = v.t[i].burst && WheelCall(N_IS_BURST.n, {h.lo, h.hi, (uint64_t)i, 1}, c) && (c.returns[0] & 0xFF);
            if (g_stuckBurst && !rim) v.t[i].left = (std::max)(0.f, wheels::kStuckTime - watch.w[i].stuck);
            v.learned = v.learned && slip.s[i].learned;
        }
        AcquireSRWLockExclusive(&g_tyresLock);
        g_tyres = v;
        ReleaseSRWLockExclusive(&g_tyresLock);
    }
    const bool verdict = watch.Step((std::max)(along, 0.f), onPower, dt);

    if (asked >= 0 && GetTickCount64() - askedAt > 500) {
        const bool burst = WheelCall(N_IS_BURST.n, {h.lo, h.hi, (uint64_t)asked, 0}, c) && (c.returns[0] & 0xFF);
        const bool rim = WheelCall(N_IS_BURST.n, {h.lo, h.hi, (uint64_t)asked, 1}, c) && (c.returns[0] & 0xFF);
        WheelLog("%s tyre: %s", kWheelNames[asked], rim ? "burst down to the rim" : burst ? "burst, but not down to the rim" : "asked to burst, but the game says it is not");
        if (rim) tries[asked] = 0;
        asked = -1;
    }
    // tyre number, down to the rim, full damage
    auto burstTyre = [&](int i) {
        if (!WheelCall(N_BURST.n, {h.lo, h.hi, (uint64_t)i, 1, AsF(1000.f)}, c)) return;
        asked = i; askedAt = GetTickCount64();
    };
    // last argument: 1 made the wheel vanish in game (2026-12-27); 0 should leave it as a loose piece
    auto takeOff = [&](int i) {
        ejecting = i; ejectAt = GetTickCount64();
        EjectCall(N_BREAK_BONE, {h.lo, h.hi, (uint64_t)(uint32_t)bone[i], 0}, c);
    };
    if (ejecting >= 0 && GetTickCount64() - ejectAt > 500) {
        const int i = ejecting;
        ejecting = -1;
        const bool broken = BoneBroken(h, bone[i]);
        const int parts = BrokenOffParts(h);
        const bool off = broken || parts > partsBefore;
        WheelLog("%s wheel, as a loose piece: %s (bone broken: %s, parts off the car: %d -> %d)", kWheelNames[i],
                 off ? "off the car" : "still on the car", broken ? "yes" : "no", partsBefore, parts);
        if (off) { gone[i] = true; watch.w[i].has = false; watch.w[i].Clear(); }
        else burstTyre(i);
    }
    static float sinceRepair = 0.f;                          // car repaired: its wheels are back
    sinceRepair += dt;
    if (sinceRepair > 1.f) {
        sinceRepair = 0.f;
        static bool sure[wheels::kMax];
        for (int i = 0; i < wheels::kMax; i++) {
            if (!gone[i]) { sure[i] = false; continue; }
            if (BoneBroken(h, bone[i])) sure[i] = true;
            else if (sure[i]) { gone[i] = sure[i] = false; watch.w[i].has = true; slip.s[i] = wheels::Spin{}; watch.Restart(); }
        }
    }
    auto throwWheel = [&](int i) {
        partsBefore = BrokenOffParts(h);
        if (g_wheelsBreak) Call(N_WHEELS, {h.lo, h.hi, 1}, c);
        StartLaunch(h, i, bone[i], body, watch.w[i].now, slip.s[i].radius);
        takeOff(i);
    };
    // one at a time: with both keys, the second wheel leaves when the mod is done with the first
    for (int i = 0; i < wheels::kFront; i++) {
        if (!byHand[i] || ejecting >= 0 || (g_launch.on && g_launch.sinceFound <= kHold)) continue;
        byHand[i] = false;
        if (gone[i] || !watch.w[i].has || !EjectReady()) continue;
        WheelLog("%s wheel: thrown with the key, at %.0f km/h", kWheelNames[i], speed * 3.6f);
        watch.w[i].Clear();
        throwWheel(i);
    }
    if (!verdict || !g_stuckBurst) return;

    // once per car: what is read, to check it against what is seen in game
    if (speed > 30.f / 3.6f) fastFor += wheels::kVerdict;
    if (!reported && speed > 30.f / 3.6f && (onPower || fastFor > 20.f)) {
        char all[120] = "";
        for (int i = 0; i < wheels::kMax; i++) if (watch.w[i].has) {
            char one[24]; sprintf_s(one, " %s %.0f%%", kWheelBones[i] + 6, watch.w[i].ratio * 100.f);
            strcat_s(all, one);
        }
        WheelLog("at %.0f km/h, turning (100%% = rolling):%s | gas %.2f, brake %.2f", speed * 3.6f, all, gas, brake);
        reported = true;
    }
    for (int i = 0; i < wheels::kMax; i++) {
        wheels::Wheel& w = watch.w[i];
        if (!w.has) continue;
        static bool told[wheels::kMax];
        if (w.stuck <= 0.f) { told[i] = false; continue; }
        if (!told[i] && w.stuck >= 1.f) {
            told[i] = true;
            WheelLog("%s wheel stuck at %.0f km/h (%.0f forwards), leaning %.0f degrees, standing still for %.1f s, under power for %.1f s, bone broken: %s, gas %.2f, brake %.2f",
                     kWheelNames[i], speed * 3.6f, along * 3.6f, wheels::Tilt(w.now), w.run, watch.settled, EjectReady() && BoneBroken(h, bone[i]) ? "yes" : "no", gas, brake);
        }
        if (w.stuck < wheels::kStuckTime || !w.touches || asked >= 0 || ejecting >= 0 || tries[i] >= 3) continue;
        const float stuckFor = w.stuck;
        w.Clear();
        if (g_ejectState != WheelState::Off && EjectReady() && BoneBroken(h, bone[i])) {   // torn off in a crash: nothing left to take off
            WheelLog("%s wheel is already off the car, not watched any more", kWheelNames[i]);
            gone[i] = true; w.has = false;
            continue;
        }
        if (g_stuckEject && EjectReady()) {
            tries[i]++;
            WheelLog("%s wheel stuck %.1f s of the last %.0f s: taking it off", kWheelNames[i], stuckFor, wheels::kMemory);
            throwWheel(i);
            continue;
        }
        // "burst" alone showed nothing in game on a jammed wheel (2026-12-27): only down to the rim counts
        if (!WheelCall(N_IS_BURST.n, {h.lo, h.hi, (uint64_t)i, 1}, c)) return;
        if (c.returns[0] & 0xFF) continue;                   // already down to the rim
        tries[i]++;
        WheelLog("%s wheel stuck %.1f s of the last %.0f s: bursting its tyre", kWheelNames[i], stuckFor, wheels::kMemory);
        burstTyre(i);
    }
}

// IndestructibleEngine (debug): as soon as the engine of your car is damaged, its damage is set back to
// zero. Setting a health in between is known to wreck an engine; zero damage was not tried in game, so
// if the engine does not get better the mod stops trying until the option is switched off and on.
void ProtectEngine() {
    static ULONGLONG wroteAt = 0;
    static float before = 1.f;
    static int fails = 0;
    static bool told = false;
    static Handle last;
    if (!g_strongEngine) { fails = 0; wroteAt = 0; told = false; return; }
    if (!g_mine.valid() || fails >= 5 || !Bool(N_EXISTS, g_mine)) return;
    if (!(last == g_mine)) { last = g_mine; wroteAt = 0; fails = 0; }
    const ULONGLONG now = GetTickCount64();
    if (wroteAt && now - wroteAt < 250) return;              // the game's reading lags
    vise_native_ctx_v1 c;
    if (!Call(N_ENG_GET, {g_mine.lo, g_mine.hi}, c)) return;
    const float health = RFloat(c);
    if (!std::isfinite(health)) return;
    if (wroteAt) {
        fails = health <= before + 0.001f ? fails + 1 : 0;
        wroteAt = 0;
        if (!fails && !told) { told = true; Log(VISE_LOG_INFO, "RelativeSpeedCrumpleRework: engine protected (%.0f%% -> %.0f%%)", before * 100.f, health * 100.f); }
        if (fails >= 5) { Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework: IndestructibleEngine has no effect (engine at %.0f%%), stopped", health * 100.f); return; }
    }
    if (health >= 0.999f) return;
    before = health;
    if (Call(N_PART_DMG, {g_mine.lo, g_mine.hi, kEnginePart, AsF(0.f), 1, 0, 0, 0, 0}, c)) wroteAt = now;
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
        if (!g_broken && g_enabled.load()) ProtectEngine();
        // every frame: the player's engine, in tiny steps
        if (!g_broken && g_enabled.load() && EngineFeatures() && !g_strongEngine && g_mine.valid()) {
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
        if (!g_broken && g_enabled.load()) { WatchDirections(); UpdateMarkers(); WatchWheels(); ThrowWheel(dt); }
        if (now - lastStep < (ULONGLONG)kPollMs) continue;
        lastStep = now;
        static bool optionsRead = false;          // ini: once, at startup
        if (!optionsRead) { optionsRead = true; LoadOptions(); }
        if (g_resetNow.exchange(false) && g_iniPath[0]) {
            DeleteFileA(g_iniPath);
            LoadSettings(true);
            Log(VISE_LOG_INFO, "RelativeSpeedCrumpleRework: settings reset to defaults");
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
    static const char kName[] = "RSC Rework (Relative Speed Crumple)", kVer[] = "Beta 1", kAuthor[] = "Kainey";
    info->name = {kName, sizeof(kName) - 1}; info->version = {kVer, sizeof(kVer) - 1}; info->author = {kAuthor, sizeof(kAuthor) - 1};

    // the hashes above were read for 1.0.2.1 and are called by hash; the names only serve this
    // check. Some VISE setups name a native differently (or not at all): note it and go on, a
    // native the game really lacks fails on its first call and turns the mod off cleanly
    for (Native* n : kAll) {
        uint64_t h = 0;
        if (host->resolve_native_name(host->ctx, {n->name, strlen(n->name)}, &h) != VISE_OK || h != n->hash)
            Log(VISE_LOG_INFO, "RelativeSpeedCrumpleRework: VISE's native map does not list %s as 0x%016llX; using the hash", n->name, (unsigned long long)n->hash);
    }
    vise_target_image_info_v1 ti{}; ti.size = sizeof(ti);
    if (host->target_image(host->ctx, &ti) == VISE_OK && ti.build.len &&
        !(ti.build.len == 7 && memcmp(ti.build.data, "1.0.2.1", 7) == 0)) {
        Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework: game build is not 1.0.2.1; not starting");
        return VISE_ERR_NOT_SUPPORTED;
    }
    bench::Init();
    // defaults are the values written at the top of this file
    if (host->register_script(host->ctx, Script, nullptr, &g_script) != VISE_OK) return VISE_ERR_UNAVAILABLE;
    if (host->register_hud(host->ctx, DrawCrashes, nullptr, &g_hud) != VISE_OK)
        Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework: no on-screen window (overlay off); CrashDisplay will show nothing");
    Log(VISE_LOG_INFO, "RelativeSpeedCrumpleRework 1.0.0 by Kainey loaded");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    g_running = false;
    DetachMenu();
    if (host && vise_handle_valid(g_hud)) host->unregister_hud(host->ctx, g_hud);
    if (host && vise_handle_valid(g_script)) host->unregister_script(host->ctx, g_script);
    g_host = nullptr;
}
