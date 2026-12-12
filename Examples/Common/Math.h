#pragma once

#include <cmath>

namespace example {
    struct Vec3
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    struct alignas(16) Mat4
    {
        float r[4][4];
    };
    static_assert(sizeof(Mat4) == 64 && alignof(Mat4) == 16);

    inline constexpr Vec3 operator+(Vec3 a, Vec3 b)
    {
        return { a.x + b.x, a.y + b.y, a.z + b.z };
    }

    inline constexpr Vec3 operator-(Vec3 a, Vec3 b)
    {
        return { a.x - b.x, a.y - b.y, a.z - b.z };
    }

    inline constexpr Vec3 operator*(Vec3 v, float s)
    {
        return { v.x * s, v.y * s, v.z * s };
    }

    inline constexpr Vec3 operator*(float s, Vec3 v)
    {
        return { s * v.x, s * v.y, s * v.z };
    }

    inline constexpr float dot(Vec3 a, Vec3 b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    inline constexpr Vec3 cross(Vec3 a, Vec3 b)
    {
        return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    inline Vec3 normalize(Vec3 v)
    {
        const float length = std::sqrt(dot(v, v));
        return { v.x / length, v.y / length, v.z / length };
    }

    // Infinite reverse-Z perspective projection: near maps to 1, infinity maps to 0.
    inline Mat4 perspective(float fovY, float aspect, float nearPlane)
    {
        const float f = 1.0f / std::tan(0.5f * fovY);
        return Mat4{ { { f / aspect, 0.0f, 0.0f, 0.0f }, { 0.0f, f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, nearPlane }, { 0.0f, 0.0f, -1.0f, 0.0f } } };
    }

    // Right-handed view matrix with world up +Y; rows match Slang's row-major transform(m, p).
    inline Mat4 lookAt(Vec3 eye, Vec3 target)
    {
        const Vec3 forward = normalize(target - eye);
        const Vec3 s = normalize(Vec3{ -forward.z, 0.0f, forward.x });
        const Vec3 u = cross(s, forward);
        return Mat4{ { { s.x, s.y, s.z, -dot(s, eye) },
                       { u.x, u.y, u.z, -dot(u, eye) },
                       { -forward.x, -forward.y, -forward.z, dot(forward, eye) },
                       { 0.0f, 0.0f, 0.0f, 1.0f } } };
    }

    inline constexpr Mat4 operator*(const Mat4& a, const Mat4& b)
    {
        Mat4 result{};
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                for (int k = 0; k < 4; ++k)
                {
                    result.r[i][j] += a.r[i][k] * b.r[k][j];
                }
            }
        }
        return result;
    }

    struct Camera
    {
        Vec3 eye{};
        Vec3 target{};
        float fovY = 0.0f;

        Mat4 viewProjection(float aspect) const
        {
            constexpr float kNearPlane = 0.1f;
            return perspective(fovY, aspect, kNearPlane) * lookAt(eye, target);
        }
    };
} // namespace example
