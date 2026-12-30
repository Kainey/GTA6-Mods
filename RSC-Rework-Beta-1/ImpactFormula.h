// The impact formula of RelativeSpeedCrumple Rework. Pure maths: no game call, so test.cpp can
// check it outside the game.
//
//   closing speed = |(vA - vB) . n|      n = normal of the surface that is hit
//   wall or scenery:  wall speed = closing speed           (vB = 0)
//   two cars:         wall speed = closing speed / 2, for each of the two
//
// The "wall speed" (shown as "EBS", equivalent barrier speed, in the ini, the log and on screen) is what goes into the damage curve: a car takes the damage it would take by
// driving straight into a wall at that speed. Mass, spin and deceleration are left out.
#pragma once
#include <cmath>
#include <initializer_list>
#include <limits>

namespace impact {

struct Vec2 { float x = 0.f, y = 0.f; };
inline float Dot2(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }

// Seen from above, every car is a rectangle of this size (an average car, plus a small margin).
// Trucks and buses are longer than that: their ends are not covered.
constexpr float kHalfLength = 2.35f + 0.15f, kHalfWidth = 0.95f + 0.15f;

struct Contact {
    bool  hit = false;
    float time = 0.f;       // seconds before the two rectangles touch (0 = touching now)
    Vec2  normal;           // direction of the push
};

// d = position of B minus A, w = speed of B minus A, fa / fb = the way each car points (any length).
// The two rectangles touch once they overlap along all four of their axes: the last axis to
// start overlapping is the side through which they meet, so it is the normal.
inline Contact Predict(Vec2 d, Vec2 w, Vec2 fa, Vec2 fb) {
    Contact out;
    const float la = std::sqrt(Dot2(fa, fa)), lb = std::sqrt(Dot2(fb, fb));
    if (!(la > 0.01f) || !(lb > 0.01f)) return out;            // car standing on its nose, or bad value
    fa = {fa.x / la, fa.y / la}; fb = {fb.x / lb, fb.y / lb};
    const Vec2 ra{fa.y, -fa.x}, rb{fb.y, -fb.x};
    const float inf = std::numeric_limits<float>::infinity();
    float enter = -inf, leave = inf;
    for (const Vec2 n : {fa, ra, fb, rb}) {
        const float size = kHalfLength * (std::fabs(Dot2(fa, n)) + std::fabs(Dot2(fb, n))) +
                           kHalfWidth  * (std::fabs(Dot2(ra, n)) + std::fabs(Dot2(rb, n)));
        const float gap = Dot2(d, n), speed = Dot2(w, n);
        if (std::fabs(speed) < 1e-4f) {
            if (std::fabs(gap) > size) return out;             // side by side, never touching
            continue;
        }
        float t0 = (-size - gap) / speed, t1 = (size - gap) / speed;
        if (t0 > t1) { const float t = t0; t0 = t1; t1 = t; }
        if (t0 > enter) { enter = t0; out.normal = n; }
        if (t1 < leave) leave = t1;
    }
    if (enter == -inf || enter > leave || leave < 0.f) return out;
    out.hit = true;
    out.time = enter > 0.f ? enter : 0.f;
    return out;
}

// Wall speed for each of two cars about to meet.
inline float CarToCar(Vec2 w, Vec2 normal) { return std::fabs(Dot2(w, normal)) * 0.5f; }

// A light loose object (cone, bin, small sign) is pushed away instead of stopping the car: the car only
// loses the part of its speed that the object takes. Mass in kg; 0 = unknown, taken as a solid obstacle.
constexpr float kLightMass = 150.f, kCarMass = 1500.f;
constexpr float kLightHold = 1.2f;      // seconds it stays in use, for an object that bounces back
inline bool  IsLight(float mass) { return mass > 0.f && mass <= kLightMass; }
inline float LightObject(float into, float mass) { return into * mass / (mass + kCarMass); }

// The wall speed a car is given, followed from pass to pass. Before the crash the newest
// prediction counts (you may brake or turn). Once the crash is about to happen the value can only
// go up, because the game slows the cars down during the crash itself.
struct Tracker {
    float speed = 0.f;      // m/s, what goes into the curve
    float hold = 0.f;       // seconds during which the last prediction is kept
    float lock = 0.f;       // seconds during which it can only go up

    void Reset() { *this = Tracker{}; }
    // predicted: wall speed of the coming crash, below 0 = nothing ahead. alone: the car's own speed.
    void Update(float predicted, bool imminent, float alone, float dt) {
        if (lock > 0.f) lock -= dt;
        if (imminent && predicted >= 0.f && lock <= 0.f) { speed = predicted; lock = 0.4f; hold = 0.7f; return; }
        if (imminent) lock = 0.4f;
        if (predicted >= 0.f) {
            if (lock <= 0.f || predicted > speed) speed = predicted;
            hold = 0.7f;
        } else if (hold > 0.f) {
            hold -= dt;
        } else {
            const float decayed = speed - 40.f * dt;
            speed = alone > decayed ? alone : decayed;
        }
    }
};

} // namespace impact
