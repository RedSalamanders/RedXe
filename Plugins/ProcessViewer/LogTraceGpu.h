#pragma once

#include <array>
#include <cstdint>
#include <d3d11.h>

inline constexpr uint32_t kTraceMaxVertices      = 24576;
inline constexpr uint32_t kTraceGpuBatchVertices = 4096;

struct TraceVertex final
{
    float x          = 0.0f;
    float y          = 0.0f;
    float r          = 0.0f;
    float g          = 0.0f;
    float b          = 0.0f;
    float a          = 0.0f;
    float distOrRamp = 0.0f;
    float mode       = 0.0f; // 0 = fill ramp, 1 = AA stroke, 2 = solid quad
};

class TraceDrawList final
{
public:
    void Reset() noexcept
    {
        _count = 0;
    }

    [[nodiscard]] uint32_t Count() const noexcept
    {
        return _count;
    }

    [[nodiscard]] const TraceVertex* Data() const noexcept
    {
        return _vertices.data();
    }

    void AddQuad(float x, float y, float width, float height, float r, float g, float b, float a) noexcept;
    void AddTriangle(float x0, float y0, float x1, float y1, float x2, float y2, float r, float g, float b, float a) noexcept;
    void AddLevelPointer(float tipX, float tipY, float width, float halfHeight, float r, float g, float b, float a) noexcept;
    void AddLineRibbonAndFill(const float* xs,
                              const float* ys,
                              uint32_t pointCount,
                              float baselineY,
                              float halfStrokeWidth,
                              float lineR,
                              float lineG,
                              float lineB,
                              float lineA,
                              float fillR,
                              float fillG,
                              float fillB,
                              float fillA,
                              bool drawFill) noexcept;

private:
    void PushTriangle(const TraceVertex& v0, const TraceVertex& v1, const TraceVertex& v2) noexcept;

    std::array<TraceVertex, kTraceMaxVertices> _vertices{};
    uint32_t _count = 0;
};

inline constexpr double kLogTraceDefaultKneeSeconds = 6.0;

[[nodiscard]] float LogTraceTimeNormalizedX(double ageSeconds, double windowSeconds, double kneeSeconds = kLogTraceDefaultKneeSeconds) noexcept;
void ComputeMonotoneCubicTangents(const float* xs, const float* ys, float* tangents, uint32_t count) noexcept;
[[nodiscard]] float EvaluateMonotoneHermite(float x0, float y0, float m0, float x1, float y1, float m1, float x) noexcept;
[[nodiscard]] uint32_t BuildLogTimeGridTicks(double windowSeconds, double* agesOut, bool* isMajorOut, uint32_t capacity) noexcept;
[[nodiscard]] uint32_t EvaluateStableLogSpline(const float* rawX,
                                               const float* rawY,
                                               uint32_t rawCount,
                                               float minY,
                                               float maxY,
                                               float* tangentsScratch,
                                               float* evalXOut,
                                               float* evalYOut,
                                               uint32_t maxEvalPoints) noexcept;

[[nodiscard]] HRESULT LogTraceGpuAcquire(ID3D11Device* device) noexcept;
void LogTraceGpuRelease() noexcept;
[[nodiscard]] HRESULT LogTraceGpuRender(ID3D11DeviceContext* context, float width, float height, const TraceDrawList& list) noexcept;
