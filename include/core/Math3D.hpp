#pragma once

#include <array>
#include <cmath>
#include <cstdint>

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3 operator+(const Vec3& o) const noexcept { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3 operator-(const Vec3& o) const noexcept { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3 operator*(float s) const noexcept { return {x * s, y * s, z * s}; }

    static constexpr float dot(const Vec3& a, const Vec3& b) noexcept {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    static constexpr Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
        return {
            a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x
        };
    }

    Vec3 normalized() const noexcept {
        float len = std::sqrt(x * x + y * y + z * z);
        if (len <= 1e-6f) return {0.0f, 0.0f, 1.0f};
        return {x / len, y / len, z / len};
    }
};

struct alignas(16) Matrix4x4 {
    std::array<std::array<float, 4>, 4> m{};

    static constexpr Matrix4x4 identity() noexcept {
        return {{{
            {1, 0, 0, 0},
            {0, 1, 0, 0},
            {0, 0, 1, 0},
            {0, 0, 0, 1}
        }}};
    }

    static constexpr Matrix4x4 multiply(const Matrix4x4& a, const Matrix4x4& b) noexcept {
        Matrix4x4 r{};
        for (int c = 0; c < 4; ++c) {
            for (int row = 0; row < 4; ++row) {
                r.m[c][row] =
                    a.m[0][row] * b.m[c][0] +
                    a.m[1][row] * b.m[c][1] +
                    a.m[2][row] * b.m[c][2] +
                    a.m[3][row] * b.m[c][3];
            }
        }
        return r;
    }

    static Matrix4x4 translation(float tx, float ty, float tz) noexcept {
        Matrix4x4 r = identity();
        r.m[3][0] = tx;
        r.m[3][1] = ty;
        r.m[3][2] = tz;
        return r;
    }

    static Matrix4x4 scale(float sx, float sy, float sz) noexcept {
        Matrix4x4 r{};
        r.m[0][0] = sx;
        r.m[1][1] = sy;
        r.m[2][2] = sz;
        r.m[3][3] = 1.0f;
        return r;
    }

    static Matrix4x4 rotationX(float rad) noexcept {
        float c = std::cos(rad);
        float s = std::sin(rad);
        return {{{
            {1,  0, 0, 0},
            {0,  c, s, 0},
            {0, -s, c, 0},
            {0,  0, 0, 1}
        }}};
    }

    static Matrix4x4 rotationY(float rad) noexcept {
        float c = std::cos(rad);
        float s = std::sin(rad);
        return {{{
            {c, 0, -s, 0},
            {0, 1,  0, 0},
            {s, 0,  c, 0},
            {0, 0,  0, 1}
        }}};
    }

    static Matrix4x4 lookAt(const Vec3& eye, const Vec3& target, const Vec3& up) noexcept {
        Vec3 f = (target - eye).normalized();
        Vec3 s = Vec3::cross(f, up).normalized();
        Vec3 u = Vec3::cross(s, f);

        return {{{
            { s.x,  u.x, -f.x, 0.0f},
            { s.y,  u.y, -f.y, 0.0f},
            { s.z,  u.z, -f.z, 0.0f},
            {-Vec3::dot(s, eye), -Vec3::dot(u, eye), Vec3::dot(f, eye), 1.0f}
        }}};
    }

    // Right-handed perspective projection, NDC z in [0, 1]
    static Matrix4x4 perspective(float fovYRad, float aspect, float zNear, float zFar) noexcept {
        float yScale = 1.0f / std::tan(fovYRad * 0.5f);
        float xScale = yScale / aspect;
        float zRange = zFar - zNear;
        return {{{
            {xScale, 0.0f,   0.0f,                     0.0f},
            {0.0f,   yScale, 0.0f,                     0.0f},
            {0.0f,   0.0f,  -zFar / zRange,           -1.0f},
            {0.0f,   0.0f,  -(zFar * zNear) / zRange,  0.0f}
        }}};
    }

    // Right-handed orthographic projection, NDC z in [0, 1]
    static Matrix4x4 orthographic(float halfHeight, float aspect, float zNear, float zFar) noexcept {
        float halfWidth = halfHeight * aspect;
        float zRange = zFar - zNear;
        return {{{
            {1.0f / halfWidth, 0.0f,              0.0f,              0.0f},
            {0.0f,             1.0f / halfHeight, 0.0f,              0.0f},
            {0.0f,             0.0f,             -1.0f / zRange,     0.0f},
            {0.0f,             0.0f,             -zNear / zRange,    1.0f}
        }}};
    }
};
