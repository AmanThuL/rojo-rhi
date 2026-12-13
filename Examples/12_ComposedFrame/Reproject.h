//----------------------------------------------------------------------------------------------------------------------
/// @file Reproject.h
/// @brief The CPU side of the upscaler's inputs: the Halton jitter and the matrices that carry a pixel to this and the last frame.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "Common/Math.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

namespace reproject {
    // A jitter in input texels, positive down, as UpscaleParams takes it.
    struct Jitter
    {
        float x = 0.0f;
        float y = 0.0f;
    };

    inline float halton(uint32_t index, uint32_t base)
    {
        float fraction = 1.0f;
        float result = 0.0f;
        for (; index > 0; index /= base)
        {
            fraction /= float(base);
            result += fraction * float(index % base);
        }
        return result;
    }

    // An 8-frame Halton(2, 3) sequence within (-0.5, 0.5).
    inline Jitter jitterFor(uint64_t frame)
    {
        return { halton(uint32_t(frame % 8) + 1, 2) - 0.5f, halton(uint32_t(frame % 8) + 1, 3) - 0.5f };
    }

    // The projection the scene is rasterized with: the clip position shifted by the jitter, scaled by w, which the divide keeps.
    // The jitter is texels down; NDC counts up, hence the sign of y.
    inline example::Mat4 jittered(const example::Mat4& viewProj, Jitter jitter, float width, float height)
    {
        example::Mat4 result = viewProj;
        for (int column = 0; column < 4; ++column)
        {
            result.r[0][column] += 2.0f * jitter.x / width * viewProj.r[3][column];
            result.r[1][column] += -2.0f * jitter.y / height * viewProj.r[3][column];
        }
        return result;
    }

    using Mat4d = std::array<std::array<double, 4>, 4>;

    inline Mat4d widen(const example::Mat4& m)
    {
        Mat4d result{};
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                result[i][j] = double(m.r[i][j]);
            }
        }
        return result;
    }

    inline example::Mat4 narrow(const Mat4d& m)
    {
        example::Mat4 result{};
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                result.r[i][j] = float(m[i][j]);
            }
        }
        return result;
    }

    inline Mat4d multiply(const Mat4d& a, const Mat4d& b)
    {
        Mat4d result{};
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                for (int k = 0; k < 4; ++k)
                {
                    result[i][j] += a[i][k] * b[k][j];
                }
            }
        }
        return result;
    }

    // Gauss-Jordan with partial pivoting; the matrices here are view-projections, which are invertible.
    inline Mat4d inverse(Mat4d m)
    {
        Mat4d result{};
        for (int i = 0; i < 4; ++i)
        {
            result[i][i] = 1.0;
        }
        for (int column = 0; column < 4; ++column)
        {
            int pivot = column;
            for (int row = column + 1; row < 4; ++row)
            {
                if (std::abs(m[row][column]) > std::abs(m[pivot][column]))
                {
                    pivot = row;
                }
            }
            std::swap(m[column], m[pivot]);
            std::swap(result[column], result[pivot]);
            const double scale = 1.0 / m[column][column];
            for (int j = 0; j < 4; ++j)
            {
                m[column][j] *= scale;
                result[column][j] *= scale;
            }
            for (int row = 0; row < 4; ++row)
            {
                if (row != column)
                {
                    const double factor = m[row][column];
                    for (int j = 0; j < 4; ++j)
                    {
                        m[row][j] -= factor * m[column][j];
                        result[row][j] -= factor * result[column][j];
                    }
                }
            }
        }
        return result;
    }

    // What the motion pass multiplies a pixel's clip position (its NDC xy, the depth, 1) by.
    struct Reprojection
    {
        example::Mat4 toCurrent;
        example::Mat4 toPrevious;
    };

    // The depth was rasterized under `rasterViewProj`, so its inverse puts the pixel on the surface the pixel saw. That point goes to
    // this frame's and the last frame's clip space under the unjittered matrices, so the jitter is not part of the motion.
    inline Reprojection reprojection(const example::Mat4& rasterViewProj, const example::Mat4& viewProj, const example::Mat4& previousViewProj)
    {
        const Mat4d inverted = inverse(widen(rasterViewProj));
        return { narrow(multiply(widen(viewProj), inverted)), narrow(multiply(widen(previousViewProj), inverted)) };
    }
} // namespace reproject
