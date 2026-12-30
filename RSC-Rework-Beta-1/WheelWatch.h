// Finds a wheel of the player's car that does not turn while the car drives. Pure maths: no game
// call, so test.cpp can check it outside the game.
//
// The game gives no wheel speed, only which way each wheel points. Every frame, the angle each
// wheel has turned since the frame before (seen from the body, so that cornering does not count)
// is added up and compared with what a rolling wheel does at that speed.
#pragma once
#include <cmath>

namespace wheels {

constexpr int   kMax       = 6;                  // tyre numbers of the game: 0 LF, 1 RF, 2 LM, 3 RM, 4 LR, 5 RR
constexpr float kRadius    = 0.33f;              // m, an ordinary car wheel
constexpr float kMinSpeed  = 10.f / 3.6f;        // m/s; slower, nothing is decided
constexpr float kWindow    = 0.1f;               // s, the tyre window's speeds are updated each time
constexpr float kVerdict   = 0.05f;              // s, one verdict per wheel each time
constexpr int   kFront     = 2;                  // only the first two (the front wheels) are ever read, Kainey's choice
constexpr float kMemory    = 60.f;               // s looked back on...
constexpr float kStuckTime = 2.f;                // ...and s stuck under power among them for the tyre to burst
constexpr float kSettle    = 0.4f;               // s under power, going forwards, before a still wheel says anything (brakes just released, end of a slide)
constexpr float kShortest  = 0.25f;              // s in a row a wheel must stand still; shorter is a knock, not a jam
constexpr int   kSlots     = 1536;               // more than kMemory / kVerdict
constexpr float kDeg       = 57.29578f;
constexpr float kThrowSpeed = 4.f / 3.f;              // a wheel that comes off leaves at this many times the car's speed...
constexpr float kThrowAngle = 5.f;               // ...and (WheelThrowAngle, to start with) this many degrees outwards from the way the car moves

struct Mat { float m[3][3] = {}; };              // columns: right, forward, up

// Rotation order 2 of the game: roll (y), then pitch (x), then yaw (z). Radians.
inline Mat FromAngles(float x, float y, float z) {
    const float cx = std::cos(x), sx = std::sin(x), cy = std::cos(y), sy = std::sin(y), cz = std::cos(z), sz = std::sin(z);
    Mat r;
    r.m[0][0] = cz * cy - sz * sx * sy; r.m[0][1] = -sz * cx; r.m[0][2] = cz * sy + sz * sx * cy;
    r.m[1][0] = sz * cy + cz * sx * sy; r.m[1][1] =  cz * cx; r.m[1][2] = sz * sy - cz * sx * cy;
    r.m[2][0] = -cx * sy;               r.m[2][1] =  sx;      r.m[2][2] = cx * cy;
    return r;
}
// b as seen from a.
inline Mat Seen(const Mat& a, const Mat& b) {
    Mat r;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++)
        for (int k = 0; k < 3; k++) r.m[i][j] += a.m[k][i] * b.m[k][j];
    return r;
}
// Degrees (0..180) between two orientations.
inline float Between(const Mat& a, const Mat& b) {
    float t = 0.f;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) t += a.m[i][j] * b.m[i][j];
    t = (t - 1.f) * 0.5f;
    return std::acos(t > 1.f ? 1.f : t < -1.f ? -1.f : t) * kDeg;
}
// Degrees the axle leans up or down from the body (0 = straight wheel; steering does not count).
inline float Tilt(const Mat& seen) {
    const float up = std::fabs(seen.m[2][0]);
    return std::asin(up > 1.f ? 1.f : up) * kDeg;
}

struct Wheel {
    bool  has = false;                           // the car has this wheel
    bool  touches = true;                        // on the ground; a wheel in the air never counts as stuck
    Mat   now;                                   // seen from the body, filled in before each Step
    Mat   last;
    float turned = 0.f;                          // degrees since the window began
    float ratio = -1.f;                          // last verdict: 0 = still, about 1 = rolling, -1 = none yet
    float run = 0.f;                             // s it has been standing still without a break
    float stuck = 0.f;                           // s stuck under power during the last kMemory seconds

    // The times it was stuck: when, and for how long. They need not follow each other.
    // The clock only runs on the ground: in the air nothing is added and nothing is forgotten.
    double clock = 0.;
    double at[kSlots] = {};
    float  lasted[kSlots] = {};
    int    next = 0;

    void Add(float seconds) { at[next] = clock; lasted[next] = seconds; next = (next + 1) % kSlots; }
    void Count() {
        stuck = 0.f;
        for (int i = 0; i < kSlots; i++) if (lasted[i] > 0.f && clock - at[i] < kMemory) stuck += lasted[i];
    }
    void Clear() { stuck = run = 0.f; for (float& x : lasted) x = 0.f; }
};

struct Watch {
    Wheel  w[kMax];
    bool   hasLast = false;
    bool   rolled = false;                       // a wheel was seen turning: this car's wheels can be read
    float  due = 0.f, window = 0.f, power = 0.f, settled = 0.f;

    void Restart() { hasLast = false; due = window = power = 0.f; for (Wheel& x : w) x.turned = x.run = 0.f; }
    void Forget()  { Restart(); for (Wheel& x : w) x.Clear(); }

    // One frame. speed: along the car, forwards. onPower: accelerating, neither brake nor handbrake, and
    // the car goes where it points. Returns true when a verdict was
    // just given (ratio is up to date; stuck always is).
    bool Step(float speed, bool onPower, float dt) {
        const float turn = speed / kRadius * kDeg * dt;      // degrees a rolling wheel turns in this frame
        for (Wheel& x : w) if (x.has) { if (dt > 0.f && x.touches) x.clock += dt; x.Count(); }
        // Too slow, a long hitch, or so fast that a wheel comes close to a full turn per frame and
        // would look still: no verdict.
        settled = onPower && speed >= kMinSpeed ? settled + dt : 0.f;
        if (speed < kMinSpeed || dt <= 0.f || dt > 0.1f || turn > 300.f) { Restart(); return false; }
        if (hasLast) {
            for (Wheel& x : w) if (x.has) x.turned += Between(x.last, x.now);
            due += turn <= 180.f ? turn : 360.f - turn;       // past half a turn, the short way round is seen
            window += dt;
            if (settled > kSettle) power += dt;
        }
        for (Wheel& x : w) x.last = x.now;
        hasLast = true;
        if (window < kVerdict) return false;
        for (Wheel& x : w) if (x.has) { x.ratio = x.turned / due; rolled |= x.ratio > 0.4f; }
        // Both front wheels can be stuck at once. Brakes are told apart by the pedals (onPower), and a
        // car none of whose wheels was ever seen turning is one whose wheels cannot be read.
        for (Wheel& x : w) {
            if (x.has && x.touches && rolled && x.ratio < 0.1f && power > 0.f) {
                const float before = x.run;
                x.run += power;
                if (x.run >= kShortest) { x.Add(before >= kShortest ? power : x.run); x.Count(); }   // the start counts too, once it is a jam
            } else x.run = 0.f;
            x.turned = 0.f;
        }
        due = window = power = 0.f;
        return true;
    }
};

// Does the car go where it points (within about 35 degrees)? If not, in a slide, a spin or backwards,
// a wheel in good order can stand still.
inline bool Straight(float forward, float total) { return forward > 0.82f * total; }

// Speed given to a wheel that comes off. (vx, vy, vz): the car's; (ox, oy): away from the car on the
// wheel's side. Turned about the vertical, so the climb or fall of the road is kept.
struct Throw { float x, y, z; };
inline Throw Thrown(float vx, float vy, float vz, float ox, float oy, float degrees = kThrowAngle) {
    const float a = (vx * oy - vy * ox >= 0.f ? degrees : -degrees) / kDeg;
    const float c = std::cos(a), s = std::sin(a);
    return {(vx * c - vy * s) * kThrowSpeed, (vx * s + vy * c) * kThrowSpeed, vz * kThrowSpeed};
}

// Turning (rad/s, world axes) of that wheel, as if it rolled on the road at the speed it is given.
// body: the car; seen: the wheel as seen from it. The wheel turns about its own axle, or it would wobble.
inline Throw Rolling(const Mat& body, const Mat& seen, const Throw& v, float radius) {
    float a[3];                                              // the axle, in the world
    for (int i = 0; i < 3; i++) a[i] = body.m[i][0] * seen.m[0][0] + body.m[i][1] * seen.m[1][0] + body.m[i][2] * seen.m[2][0];
    const float speed = std::sqrt(v.x * v.x + v.y * v.y);
    const float rate = (a[1] * v.x - a[0] * v.y >= 0.f ? speed : -speed) / (radius > 0.2f ? radius : 0.2f);   // axle . (up x way)
    return {a[0] * rate, a[1] * rate, a[2] * rate};
}

// ---------------------------------------------------------------- tyre window --
// Speed of one wheel at its tread, from its orientation alone. A wheel can turn more than half a turn
// between two frames, so each reading is taken as the one that carries on from the frame before.
struct Spin {
    Mat   last;
    bool  hasLast = false, hasRate = false;
    float rate = 0.f, odd = 0.f, sum = 0.f, time = 0.f;      // rad/s, s, rad and s of the current window
    float turning = 0.f;                                     // rad/s, smoothed, no sign
    float radius = kRadius;                                  // m, learned while driving (see Slip)
    bool  learned = false;

    void Frame(const Mat& now, float speed, float dt) {
        constexpr float kTurn = 6.2831853f;
        if (!hasLast || dt <= 0.f || dt > 0.1f) { last = now; hasLast = true; hasRate = false; sum = time = 0.f; return; }
        const Mat r = Seen(last, now);
        last = now;
        const float a = std::atan2(r.m[2][1] - r.m[1][2], r.m[1][1] + r.m[2][2]);   // about the axle
        const float rolls = speed / radius * dt;
        auto closest = [&](float goal) { return a + kTurn * std::round((goal - a) / kTurn); };
        const float p = closest(rolls), m = closest(-rolls);       // either way round: the sides may be mirrored
        const float roll = std::fabs(p - rolls) < std::fabs(m + rolls) ? p : m;
        float turn = hasRate ? closest(rate * dt) : roll;
        if (hasRate && std::fabs(a) < 0.01f && std::fabs(turn) > 3.f && std::fabs(rolls - kTurn) > 0.5f) turn = a;   // stopped dead
        // took a wrong turn count (hitch...) while the wheel simply rolls: back to it
        if (std::fabs(std::fabs(roll) - rolls) < 0.08f * rolls && std::fabs(std::fabs(turn) - rolls) > 0.3f * rolls) odd += dt; else odd = 0.f;
        if (odd > 0.5f) { turn = roll; odd = 0.f; }
        rate = turn / dt; hasRate = true;
        sum += turn; time += dt;
    }
    float Speed() const { return turning * radius; }         // m/s
    // How far under the hub the ground can be for the wheel to touch it (m), with some margin. The
    // learned size can come out too small after long wheelspin, hence the floor.
    float Reach() const { return !learned ? 0.6f : (radius > 0.3f ? radius : 0.3f) + 0.15f; }
};

enum class Grip { Air, Stopped, Grips, Slides, Locked, Spins };
inline Grip Judge(float wheel, float car) {                  // m/s
    if (car < 0.8f && wheel < 1.2f) return Grip::Stopped;
    const float gap = wheel - car, normal = car * 0.12f > 1.2f ? car * 0.12f : 1.2f;
    if (std::fabs(gap) < normal) return Grip::Grips;
    if (gap > 0.f) return Grip::Spins;
    return wheel < car * 0.15f ? Grip::Locked : Grip::Slides;
}

struct Slip {
    Spin  s[kMax];
    float time = 0.f, before = 0.f, accel = 0.f;

    // One frame, after w[].now is filled in. released: neither brake nor handbrake. Returns true when
    // the wheels' speeds were just updated.
    bool Step(const Wheel (&w)[kMax], float speed, bool released, float dt) {
        for (int i = 0; i < kMax; i++) if (w[i].has) s[i].Frame(w[i].now, speed, dt);
        time += dt;
        if (time < kWindow) return false;
        for (Spin& x : s) if (x.time > 0.f) { x.turning += (std::fabs(x.sum / x.time) - x.turning) * 0.6f; x.sum = x.time = 0.f; }
        accel += ((speed - before) / time - accel) * 0.3f;
        before = speed; time = 0.f;
        // Wheel size: at a steady speed, when both wheels of an axle turn alike, they are rolling.
        if (released && speed > 20.f / 3.6f && std::fabs(accel) < 1.f)
            for (int i = 0; i < kMax; i += 2) {
                Spin &l = s[i], &r = s[i + 1];
                if (!w[i].has || !w[i + 1].has || !w[i].touches || !w[i + 1].touches || l.turning < 1.f || r.turning < 1.f) continue;
                const float a = speed / l.turning, b = speed / r.turning;
                if (a < 0.2f || a > 0.9f || b < 0.2f || b > 0.9f || std::fabs(a - b) > 0.05f * a) continue;
                l.radius = l.learned ? l.radius + (a - l.radius) * 0.05f : a; l.learned = true;
                r.radius = r.learned ? r.radius + (b - r.radius) * 0.05f : b; r.learned = true;
            }
        return true;
    }
};

} // namespace wheels
