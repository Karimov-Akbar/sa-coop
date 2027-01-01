#pragma once
// Basic engine math types (layout-compatible with gta_sa.exe 1.0 US).
#include <cstddef>
#include <cmath>
#include <cstdint>

namespace game {

struct CVector {
    float x = 0, y = 0, z = 0;
    CVector() = default;
    constexpr CVector(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
    CVector operator+(const CVector& o) const { return {x + o.x, y + o.y, z + o.z}; }
    CVector operator-(const CVector& o) const { return {x - o.x, y - o.y, z - o.z}; }
    CVector operator*(float s) const { return {x * s, y * s, z * s}; }
    CVector& operator+=(const CVector& o) {
        x += o.x;
        y += o.y;
        z += o.z;
        return *this;
    }
    float Length() const { return std::sqrt(x * x + y * y + z * z); }
    float Length2D() const { return std::sqrt(x * x + y * y); }
    float Dot(const CVector& o) const { return x * o.x + y * o.y + z * o.z; }
    CVector Cross(const CVector& o) const { return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x}; }
    CVector Normalized() const {
        float l = Length();
        return l > 1e-6f ? CVector{x / l, y / l, z / l} : CVector{0, 0, 1};
    }
};
static_assert(sizeof(CVector) == 12);

struct CVector2D {
    float x = 0, y = 0;
};

struct RwV3d {
    float x, y, z;
};

struct RwRGBA {
    uint8_t r, g, b, a;
};

struct CRGBA {
    uint8_t r = 255, g = 255, b = 255, a = 255;
};

// RwMatrix-compatible matrix (CMatrix adds attachment fields after it).
struct CMatrix {
    CVector right;
    uint32_t flags;
    CVector forward;  // "up" in RW terms; SA calls it forward (Y axis)
    uint32_t pad1;
    CVector up;       // "at" in RW terms; Z axis
    uint32_t pad2;
    CVector pos;
    uint32_t pad3;
    void* attachMatrix;
    bool ownsAttachedMatrix;
    uint8_t pad4[3];
};
#ifndef _WIN64  // the x64 target gets this structure's fields from the build's layouts; the view is the 32-bit one
static_assert(sizeof(CMatrix) == 0x48);
#else
static_assert(sizeof(CMatrix) == 80);
static_assert(offsetof(CMatrix, right) == 0);
static_assert(offsetof(CMatrix, forward) == 16);
static_assert(offsetof(CMatrix, up) == 32);
static_assert(offsetof(CMatrix, pos) == 48);
static_assert(offsetof(CMatrix, attachMatrix) == 64);
static_assert(offsetof(CMatrix, ownsAttachedMatrix) == 72);
#endif

struct CQuaternion {
    float x = 0, y = 0, z = 0, w = 1;
};

// Simple transform used by CPlaceable when no matrix is allocated.
struct CSimpleTransform {
    CVector pos;
    float heading;
};

inline float WrapAngle(float a) {
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    return a;
}

inline float LerpAngle(float a, float b, float t) { return WrapAngle(a + WrapAngle(b - a) * t); }

}  // namespace game
