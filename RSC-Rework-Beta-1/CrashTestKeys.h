// Test keys taken from CrumpleDebug: a parked car 100 m ahead in three orientations, and a speed
// limiter. Nothing here changes how cars crumple. Off unless CrashTestMode=1 in the ini.
// Included inside the anonymous namespace of RelativeSpeedCrumpleRework.cpp.
//
// Numpad (NumLock on):
//   1 / 2 / 3  a parked car 100 m ahead: same way as you / side on (90) / facing you (180)
//   0          hold the car you drive at the set speed (on / off), 100 km/h to start with
//   6 / 4      set speed +10 / -10 km/h (hold to repeat)

namespace bench {

constexpr float    kDistance   = 100.f;                   // metres ahead
constexpr float    kHoldAccel  = 15.f;                    // m/s2, to reach the held speed
constexpr float    kReleaseAt  = 8.f;                     // m, centre to centre: let go just before the crash
constexpr int      kKmhStart = 100, kKmhStep = 10, kKmhMin = 10, kKmhMax = 400;
constexpr uint64_t kOnFoot     = 0xBF0A70C52349C98Full;   // Vapid Stanier G2: the car put there when you are on foot
constexpr float    kPi         = 3.14159265358979f;

const Native N_PLAYER_PED {"PLAYER_PED_ID",                 0x6471F11FF69D8A77ull};
const Native N_VEH_USING  {"GET_VEHICLE_PED_IS_USING",      0xE5D157829F6B52FEull};
const Native N_NEARBY     {"GET_PED_NEARBY_VEHICLES",       0x05DEF27D30079634ull};
const Native N_EXISTS     {"DOES_ENTITY_EXIST",             0xD1F0E9882BD42914ull};
const Native N_COORDS     {"GET_ENTITY_COORDS",             0x6C660BB25792A0F9ull};
const Native N_FORWARD    {"GET_ENTITY_FORWARD_VECTOR",     0xA44F6468DBED263Full};
const Native N_SPEED      {"GET_ENTITY_SPEED",              0x5ACC207E04945AEFull};
const Native N_MODEL_OF   {"GET_ENTITY_MODEL",              0x6DEF2C9A2589560Cull};
const Native N_AS_MISSION {"SET_ENTITY_AS_MISSION_ENTITY",  0xF7D1A79123E63D77ull};
const Native N_DELETE     {"DELETE_ENTITY",                 0x42E65B68B32C7387ull};
const Native N_GROUND_Z   {"GET_GROUND_Z_AND_NORMAL",       0x9CE61954D5D63565ull};
const Native N_REQ_MODEL  {"REQUEST_MODEL",                 0x9DB903CF05D701C5ull};
const Native N_HAS_MODEL  {"HAS_MODEL_LOADED",              0x622A2E49ED7C4747ull};
const Native N_FREE_MODEL {"SET_MODEL_AS_NO_LONGER_NEEDED", 0xD742B065B5269106ull};
const Native N_ON_WHEELS  {"IS_VEHICLE_ON_ALL_WHEELS",      0xD69AB11FF2A2EE6Aull};
const Native N_SET_SPEED  {"SET_VEHICLE_FORWARD_SPEED",     0x60ED09180606D50Bull};
const Native N_ON_GROUND  {"SET_VEHICLE_ON_GROUND_PROPERLY",0xFE1F80AD8D9CCCDAull};
// VISE's own: the tracked ones hand back the car but only exist since VISE 1.0.0
const Native N_CREATE     {"VISE::_CREATE_VEHICLE",         0x5649534543525631ull};
const Native N_CREATE_TR  {"VISE::_CREATE_VEHICLE_TRACKED", 0x5649534554525631ull};
const Native N_RESULT     {"VISE::_CREATE_RESULT",          0x5649534554525231ull};
const Native N_RELEASE    {"VISE::_CREATE_RELEASE",         0x5649534554525831ull};

std::atomic<bool>  g_on{false};                           // CrashTestMode=1
bool g_stopped = false;                                   // a native failed: only the test keys stop
std::atomic<bool>  g_hold{false};
std::atomic<int>   g_kmh{kKmhStart};
std::atomic<const char*> g_msg{nullptr};
std::atomic<ULONGLONG>   g_msgUntil{0};
Handle g_target;                                          // the car we put there

void Say(const char* text, ULONGLONG ms = 3000) {         // text must be a literal
    g_msg = text; g_msgUntil = GetTickCount64() + ms;
    Log(VISE_LOG_INFO, "RelativeSpeedCrumpleRework (test keys): %s", text);
}

struct V3 { float x = 0, y = 0, z = 0; };
using Ctx = vise_native_ctx_v1;

vise_status_t TRaw(const Native& n, std::initializer_list<uint64_t> args, Ctx& c) {
    memset(&c, 0, sizeof(c));
    c.size = sizeof(c);
    c.arg_count = (uint32_t)args.size();
    uint32_t i = 0;
    for (uint64_t a : args) c.args[i++] = a;
    return g_host->invoke_native(g_host->ctx, n.hash, &c);
}
bool TCall(const Native& n, std::initializer_list<uint64_t> args, Ctx& c) {
    if (g_stopped) return false;
    vise_status_t st = TRaw(n, args, c);
    if (st == VISE_OK) return true;
    g_stopped = true; g_hold = false;
    Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework (test keys): off: %s -> %s", n.name, vise_status_name(st));
    return false;
}
uint64_t XY(const V3& v) { return AsF(v.x) | (AsF(v.y) << 32); }
V3 RV(const Ctx& c) { V3 v; memcpy(&v, c.returns, 12); return v; }
bool TBool(const Native& n, const Handle& h) { Ctx c; return TCall(n, {h.lo, h.hi}, c) && (c.returns[0] & 0xFF); }
bool Coords(const Handle& h, V3& v) {
    Ctx c; if (!TCall(N_COORDS, {h.lo, h.hi, 1}, c)) return false;
    v = RV(c); return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
float Dist(const V3& a, const V3& b) { float x = a.x-b.x, y = a.y-b.y, z = a.z-b.z; return std::sqrt(x*x + y*y + z*z); }

struct Hold { float last = -1.f; };
float HoldStep(Hold& s, float speed, bool onWheels, float dt, bool& hit) {
    float limit = 40.f * dt; if (limit < 0.6f) limit = 0.6f;
    hit = s.last >= 0.f && s.last - speed > limit;
    if (hit) { s.last = -1.f; return -1.f; }
    s.last = speed;
    float gap = (float)g_kmh.load() / 3.6f - speed, step = kHoldAccel * dt;
    if (!onWheels || std::fabs(gap) < 0.05f) return -1.f;
    s.last = speed + (gap > step ? step : gap < -step ? -step : gap);
    return s.last;
}

enum class Spawn { Idle, Model, Result, Near };
Spawn g_spawn = Spawn::Idle;
float g_turn = 0.f;            // 0, 90 or 180 degrees, in radians
V3 g_spot;
uint64_t g_model = kOnFoot;    // the model being put there
uint32_t g_request = 0;
ULONGLONG g_spawnStart = 0, g_freeModelAt = 0;
bool g_tracked = false;

Handle Player() { Ctx c; return TCall(N_PLAYER_PED, {}, c) ? Handle{c.returns[0], c.returns[1]} : Handle{}; }
Handle CarOf(const Handle& ped) { Ctx c; return TCall(N_VEH_USING, {ped.lo, ped.hi, 0}, c) ? Handle{c.returns[0], c.returns[1]} : Handle{}; }

// The ground at (x, y) closest to height z: looks from several heights so that hills work and
// a bridge overhead is not picked.
float GroundNear(float x, float y, float z) {
    float best = z; bool any = false;
    for (float up : {2.f, 5.f, 10.f, 20.f, 40.f}) {
        alignas(16) float out[4] = {}; alignas(16) float normal[4] = {};
        V3 p{x, y, z + up}; Ctx c;
        if (!TCall(N_GROUND_Z, {XY(p), AsF(p.z), (uint64_t)(uintptr_t)out, (uint64_t)(uintptr_t)normal}, c)) break;
        if (!(c.returns[0] & 0xFF) || !std::isfinite(out[0])) continue;
        if (!any || std::fabs(out[0] - z) < std::fabs(best - z)) { best = out[0]; any = true; }
    }
    return best;
}

void RemoveTarget(const Handle& mine) {
    if (g_target.valid() && !(g_target == mine) && TBool(N_EXISTS, g_target)) {
        Ctx c; alignas(16) Handle h = g_target;
        TCall(N_AS_MISSION, {h.lo, h.hi, 1, 1}, c);
        TCall(N_DELETE, {(uint64_t)(uintptr_t)&h}, c);
    }
    g_target = Handle{};
}

void EndSpawn() { g_spawn = Spawn::Idle; g_freeModelAt = GetTickCount64() + 3000; }

void AskCar(float turnDeg, const Handle& mine) {
    if (g_spawn == Spawn::Model || g_spawn == Spawn::Result) return;       // one is on its way
    g_turn = turnDeg * kPi / 180.f;
    Ctx c;
    uint64_t model = kOnFoot;
    if (mine.valid()) { if (!TCall(N_MODEL_OF, {mine.lo, mine.hi}, c)) return; if (c.returns[0]) model = c.returns[0]; }
    if (g_freeModelAt && model != g_model) TCall(N_FREE_MODEL, {g_model}, c);   // the last one is no longer needed
    g_model = model;
    if (!TCall(N_REQ_MODEL, {g_model}, c)) return;
    g_freeModelAt = 0;
    g_spawnStart = GetTickCount64();
    g_spawn = Spawn::Model;
    Say(turnDeg < 45.f ? "Voiture \xC3\xA0 100 m (m\xC3\xAAme sens)" : turnDeg < 135.f ? "Voiture \xC3\xA0 100 m (90\xC2\xB0)" : "Voiture \xC3\xA0 100 m (180\xC2\xB0, face \xC3\xA0 toi)");
}

void Adopt(const Handle& h) {
    g_target = h;
    Ctx c; TCall(N_AS_MISSION, {h.lo, h.hi, 1, 1}, c);
}

void SpawnStep(const Handle& ped, const Handle& mine) {
    Ctx c;
    ULONGLONG waited = GetTickCount64() - g_spawnStart;
    if (g_spawn == Spawn::Model) {
        if (waited > 10000) { Say("La voiture n'a pas pu \xC3\xAAtre cr\xC3\xA9\xC3\xA9" "e"); EndSpawn(); return; }
        if (!TCall(N_HAS_MODEL, {g_model}, c) || !(c.returns[0] & 0xFF)) return;
        const Handle& from = mine.valid() ? mine : ped;
        V3 pos, fwd;
        if (!Coords(from, pos) || !TCall(N_FORWARD, {from.lo, from.hi}, c)) return;
        fwd = RV(c);
        float len = std::sqrt(fwd.x * fwd.x + fwd.y * fwd.y);
        if (!(len > 0.1f)) return;
        fwd.x /= len; fwd.y /= len;
        RemoveTarget(mine);                                                // the last wreck may be right there
        g_spot = {pos.x + fwd.x * kDistance, pos.y + fwd.y * kDistance, 0.f};
        g_spot.z = GroundNear(g_spot.x, g_spot.y, pos.z) + 0.5f;
        float heading = std::atan2(-fwd.x, fwd.y) + g_turn;
        if (heading > kPi) heading -= 2.f * kPi;
        vise_status_t st = TRaw(g_tracked ? N_CREATE_TR : N_CREATE, {g_model, XY(g_spot), AsF(g_spot.z), AsF(heading)}, c);
        if (st != VISE_OK) {
            if (g_tracked) { g_tracked = false; return; }                  // try the older way next frame
            Log(VISE_LOG_WARN, "RelativeSpeedCrumpleRework (test keys): VISE::_CREATE_VEHICLE -> %s", vise_status_name(st));
            Say("VISE refuse de cr\xC3\xA9" "er la voiture (voir vise.log)", 6000); EndSpawn(); return;
        }
        if (g_tracked) { g_request = (uint32_t)c.returns[0]; if (g_request) g_spawn = Spawn::Result; return; }
        int32_t took = (int32_t)c.returns[0];
        if (took == 1) { g_spawn = Spawn::Near; g_freeModelAt = GetTickCount64() + 5000; }
        else if (took < 0) { Say("VISE refuse de cr\xC3\xA9" "er la voiture (voir vise.log)", 6000); EndSpawn(); }
        return;                                                            // 0 = busy: again next frame
    }
    if (g_spawn == Spawn::Result) {
        if (!TCall(N_RESULT, {g_request}, c)) return;
        int32_t state = (int32_t)c.returns[0]; Handle h{c.returns[1], c.returns[2]};
        if (state == 1 && waited < 15000) return;
        Ctx r; TCall(N_RELEASE, {g_request}, r);
        if (state == 2 && h.valid()) { Adopt(h); TCall(N_ON_GROUND, {h.lo, h.hi, 1, 0, 0}, c); }
        else Say("La voiture n'a pas pu \xC3\xAAtre cr\xC3\xA9\xC3\xA9" "e");
        EndSpawn();
    }
}

// VISE before 1.0.0 does not say which car it made: pick it up from the game's nearby-car list
// (reach about 50-60 m), so its crumple value is set well before you get to it.
void FindTarget(const Handle& ped, const Handle& mine) {
    static uint64_t out alignas(16); out = 0;
    Ctx c;
    if (!TCall(N_NEARBY, {ped.lo, ped.hi, (uint64_t)(uintptr_t)&out}, c) || out < 0x10000) return;
    uint8_t head[0x28]; if (!ReadBlock((uintptr_t)out, head, sizeof(head))) return;
    uint32_t count, cap, stride; memcpy(&count, head + 8, 4); memcpy(&cap, head + 12, 4); memcpy(&stride, head + 16, 4);
    if (stride != 16 || (head[0x14] & 1) || count > cap || cap > 512) return;
    static Handle near_[64]; if (count > 64) count = 64;
    if (count && !ReadBlock((uintptr_t)out + 0x28, near_, count * sizeof(Handle))) return;
    for (uint32_t i = 0; i < count; i++) {
        V3 p;
        if (!near_[i].valid() || near_[i] == mine || !TCall(N_MODEL_OF, {near_[i].lo, near_[i].hi}, c) || c.returns[0] != g_model) continue;
        if (Coords(near_[i], p) && Dist(p, g_spot) < 5.f) { Adopt(near_[i]); g_spawn = Spawn::Idle; return; }
    }
}

bool InFront() {
    HWND fg = GetForegroundWindow(); DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}
bool Down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

struct Key {
    int vk; bool was = false; ULONGLONG next = 0;
    bool Pressed(bool listen, bool repeat = false) {
        bool down = Down(vk);
        ULONGLONG now = GetTickCount64();
        bool fire = listen && down && (!was || (repeat && now >= next));
        if (fire) next = now + (was ? 80 : 400);
        was = down;
        return fire;
    }
};

void SetKmh(int v) { g_kmh = v < kKmhMin ? kKmhMin : v > kKmhMax ? kKmhMax : v; }

void Init() {
    uint64_t h = 0;
    g_tracked = g_host->resolve_native_name(g_host->ctx, {N_RESULT.name, strlen(N_RESULT.name)}, &h) == VISE_OK && h == N_RESULT.hash;
}

// Called every frame from the script.
void Frame(float dt) {
    static Key same{VK_NUMPAD1}, side{VK_NUMPAD2}, face{VK_NUMPAD3}, hold{VK_NUMPAD0}, faster{VK_NUMPAD6}, slower{VK_NUMPAD4};
    static Hold keep;
    static float lastDist = -1.f;
    static Handle heldCar;
    static ULONGLONG lastNear = 0;
    if (!g_on.load() || g_stopped) return;
    if (dt > 0.05f) dt = 0.05f;
    if (dt < 0.001f) dt = 0.001f;
    ULONGLONG now = GetTickCount64();

    int32_t menu = 0; g_host->is_menu_open(g_host->ctx, &menu);
    bool listen = !menu && InFront();
    bool k1 = same.Pressed(listen), k2 = side.Pressed(listen), k3 = face.Pressed(listen), k0 = hold.Pressed(listen);
    if (faster.Pressed(listen, true)) SetKmh(g_kmh + kKmhStep);
    if (slower.Pressed(listen, true)) SetKmh(g_kmh - kKmhStep);

    Handle ped = Player();
    if (!ped.valid()) { g_hold = false; return; }
    Handle mine = CarOf(ped);
    if (g_stopped) return;
    if (g_target.valid() && !TBool(N_EXISTS, g_target)) g_target = Handle{};
    if (!(heldCar == mine)) { heldCar = mine; g_hold = false; }

    // the car 100 m ahead
    if (k1) AskCar(0.f, mine); else if (k2) AskCar(90.f, mine); else if (k3) AskCar(180.f, mine);
    if (g_spawn == Spawn::Near) { if (now - lastNear > 200) { lastNear = now; FindTarget(ped, mine); } }
    else if (g_spawn != Spawn::Idle) SpawnStep(ped, mine);
    if (g_freeModelAt && now > g_freeModelAt) { Ctx c; g_freeModelAt = 0; TCall(N_FREE_MODEL, {g_model}, c); }

    // the speed limiter
    if (k0) {
        if (g_hold) g_hold = false;
        else if (mine.valid()) { g_hold = true; keep = Hold{}; lastDist = -1.f; }
        else Say("Monte dans une voiture d'abord");
    }
    if (!g_hold) return;
    // hands off just before the target, so the crash itself is all the game's
    V3 a, b;
    if (g_target.valid() && !(g_target == mine) && Coords(mine, a) && Coords(g_target, b)) {
        float d = Dist(a, b);
        bool closing = lastDist >= 0.f && d < lastDist;
        lastDist = d;
        if (closing && d < kReleaseAt) { g_hold = false; return; }
    } else lastDist = -1.f;
    Ctx c;
    if (!TCall(N_SPEED, {mine.lo, mine.hi}, c)) return;
    float speed = RFloat(c);
    if (!std::isfinite(speed)) return;
    bool hit = false;
    float set = HoldStep(keep, speed, TBool(N_ON_WHEELS, mine), dt, hit);
    if (hit) { g_hold = false; return; }
    if (set >= 0.f) TCall(N_SET_SPEED, {mine.lo, mine.hi, AsF(set), 0}, c);
}

void Draw(const vise_draw_api_v1* d) {
    if (!g_on.load() || !d || !d->draw_text || !d->draw_rect) return;
    auto text = [&](float y, const char* s, float r, float g, float b) {
        d->draw_text(d->ctx, d->viewport_width * 0.5f, y, vise_str_view_t{s, strlen(s)}, 1.2f, r, g, b, 1.f, VISE_TEXT_ALIGN_CENTER);
    };
    char line[64];
    snprintf(line, sizeof(line), "%d km/h : %s", g_kmh.load(), g_hold.load() ? "ON" : "off");
    d->draw_rect(d->ctx, d->viewport_width * 0.5f - 110.f, 14.f, 220.f, 34.f, 0.f, 0.f, 0.f, 0.55f, 6.f);
    if (g_hold) text(20.f, line, 0.4f, 1.f, 0.4f); else text(20.f, line, 1.f, 1.f, 1.f);
    if (const char* m = g_msg.load(); m && GetTickCount64() < g_msgUntil.load()) text(54.f, m, 1.f, 1.f, 0.6f);
}

} // namespace bench
