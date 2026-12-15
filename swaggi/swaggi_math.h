#pragma once
#include <cmath>

namespace SwagGI {

// raylib (and some other engines) #define PI. Hide the macro while the constant
// below is declared, then restore it so the host's own code keeps working.
// (Inside swaggi code, later uses of PI expand to the macro's literal - same value.)
#pragma push_macro("PI")
#undef PI
constexpr float PI         = 3.14159265358979f;
constexpr float INV_PI     = 1.f / PI;
constexpr float TWO_PI     = 2.f * PI;
#pragma pop_macro("PI")
constexpr float PHI_GOLDEN = 1.61803398875f;   // (1 + sqrt(5)) / 2

inline float clamp(float v, float lo, float hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

inline float lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

// ---------------------------------------------------------------------------
// Vec3 — engine-agnostic 3D vector
// ---------------------------------------------------------------------------
struct Vec3 {
    float x = 0.f, y = 0.f, z = 0.f;

    Vec3 operator+(Vec3 b)  const { return {x+b.x, y+b.y, z+b.z}; }
    Vec3 operator-(Vec3 b)  const { return {x-b.x, y-b.y, z-b.z}; }
    Vec3 operator*(float s) const { return {x*s,   y*s,   z*s  }; }
    Vec3 operator-()        const { return {-x, -y, -z};           }

    float dot(Vec3 b)  const { return x*b.x + y*b.y + z*b.z; }
    float lenSq()      const { return dot(*this);              }
    float len()        const { return std::sqrt(lenSq());      }
    Vec3  norm()       const {
        float l = len();
        return *this * (l > 1e-6f ? 1.f / l : 0.f);
    }

    Vec3 cross(Vec3 b) const {
        return { y*b.z - z*b.y,
                 z*b.x - x*b.z,
                 x*b.y - y*b.x };
    }
};

// ---------------------------------------------------------------------------
// RGB — linear colour, no gamma, channels may exceed [0,1] for HDR
// ---------------------------------------------------------------------------
struct RGB {
    float r = 0.f, g = 0.f, b = 0.f;

    RGB operator+(RGB o)   const { return {r+o.r, g+o.g, b+o.b}; }
    RGB operator*(float s) const { return {r*s,   g*s,   b*s  }; }
    RGB operator*(RGB o)   const { return {r*o.r, g*o.g, b*o.b}; }
    RGB& operator+=(RGB o)       { r+=o.r; g+=o.g; b+=o.b; return *this; }
    RGB  clamped()         const { return {clamp(r,0.f,1.f), clamp(g,0.f,1.f), clamp(b,0.f,1.f)}; }
};

inline RGB lerpRGB(RGB a, RGB b, float t) {
    return { lerp(a.r,b.r,t), lerp(a.g,b.g,t), lerp(a.b,b.b,t) };
}

} // namespace SwagGI
