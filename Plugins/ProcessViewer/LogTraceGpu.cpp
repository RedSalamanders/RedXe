#include "LogTraceGpu.h"

#include "TracePixelShader.h"
#include "TraceVertexShader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#pragma warning(pop)

namespace
{
struct TraceConstants final
{
    float targetSize[4];
};

class LogTraceGpuResources final
{
public:
    LogTraceGpuResources() = default;
    ~LogTraceGpuResources()
    {
        Reset();
    }

    LogTraceGpuResources(const LogTraceGpuResources&)            = delete;
    LogTraceGpuResources& operator=(const LogTraceGpuResources&) = delete;

    [[nodiscard]] HRESULT Initialize(ID3D11Device* device) noexcept
    {
        if (! device)
        {
            return E_POINTER;
        }
        if (_vertexBuffer)
        {
            return _deviceIdentity == device ? S_OK : E_UNEXPECTED;
        }
        auto scratch = std::unique_ptr<TraceDrawList>{new (std::nothrow) TraceDrawList};
        if (! scratch)
            return E_OUTOFMEMORY;

        wil::com_ptr_nothrow<ID3D11VertexShader> vertexShader;
        HRESULT result = device->CreateVertexShader(g_TraceVertexShader, sizeof(g_TraceVertexShader), nullptr, vertexShader.put());
        if (FAILED(result))
        {
            return result;
        }

        wil::com_ptr_nothrow<ID3D11PixelShader> pixelShader;
        result = device->CreatePixelShader(g_TracePixelShader, sizeof(g_TracePixelShader), nullptr, pixelShader.put());
        if (FAILED(result))
        {
            return result;
        }

        constexpr D3D11_INPUT_ELEMENT_DESC layout[3]{
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        wil::com_ptr_nothrow<ID3D11InputLayout> inputLayout;
        result = device->CreateInputLayout(layout, 3, g_TraceVertexShader, sizeof(g_TraceVertexShader), inputLayout.put());
        if (FAILED(result))
        {
            return result;
        }

        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.ByteWidth      = sizeof(TraceConstants);
        cbDesc.Usage          = D3D11_USAGE_DYNAMIC;
        cbDesc.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        wil::com_ptr_nothrow<ID3D11Buffer> constantBuffer;
        result = device->CreateBuffer(&cbDesc, nullptr, constantBuffer.put());
        if (FAILED(result))
        {
            return result;
        }

        D3D11_BUFFER_DESC vbDesc{};
        vbDesc.ByteWidth      = sizeof(TraceVertex) * kTraceGpuBatchVertices;
        vbDesc.Usage          = D3D11_USAGE_DYNAMIC;
        vbDesc.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
        vbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        wil::com_ptr_nothrow<ID3D11Buffer> vertexBuffer;
        result = device->CreateBuffer(&vbDesc, nullptr, vertexBuffer.put());
        if (FAILED(result))
        {
            return result;
        }

        D3D11_RASTERIZER_DESC rasterizerDesc{};
        rasterizerDesc.FillMode        = D3D11_FILL_SOLID;
        rasterizerDesc.CullMode        = D3D11_CULL_NONE;
        rasterizerDesc.DepthClipEnable = TRUE;
        wil::com_ptr_nothrow<ID3D11RasterizerState> rasterizer;
        result = device->CreateRasterizerState(&rasterizerDesc, rasterizer.put());
        if (FAILED(result))
        {
            return result;
        }

        D3D11_DEPTH_STENCIL_DESC depthDesc{};
        depthDesc.DepthEnable    = FALSE;
        depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        depthDesc.DepthFunc      = D3D11_COMPARISON_ALWAYS;
        wil::com_ptr_nothrow<ID3D11DepthStencilState> depthState;
        result = device->CreateDepthStencilState(&depthDesc, depthState.put());
        if (FAILED(result))
        {
            return result;
        }

        D3D11_BLEND_DESC blendDesc{};
        D3D11_RENDER_TARGET_BLEND_DESC& target = blendDesc.RenderTarget[0];
        target.BlendEnable                     = TRUE;
        target.SrcBlend                        = D3D11_BLEND_SRC_ALPHA;
        target.DestBlend                       = D3D11_BLEND_INV_SRC_ALPHA;
        target.BlendOp                         = D3D11_BLEND_OP_ADD;
        target.SrcBlendAlpha                   = D3D11_BLEND_ONE;
        target.DestBlendAlpha                  = D3D11_BLEND_INV_SRC_ALPHA;
        target.BlendOpAlpha                    = D3D11_BLEND_OP_ADD;
        target.RenderTargetWriteMask           = D3D11_COLOR_WRITE_ENABLE_ALL;
        wil::com_ptr_nothrow<ID3D11BlendState> blendState;
        result = device->CreateBlendState(&blendDesc, blendState.put());
        if (FAILED(result))
        {
            return result;
        }

        Reset();
        _drawScratch    = std::move(scratch);
        _deviceIdentity = device;
        _vertexShader   = std::move(vertexShader);
        _pixelShader    = std::move(pixelShader);
        _inputLayout    = std::move(inputLayout);
        _constantBuffer = std::move(constantBuffer);
        _vertexBuffer   = std::move(vertexBuffer);
        _rasterizer     = std::move(rasterizer);
        _depthState     = std::move(depthState);
        _blendState     = std::move(blendState);
        return S_OK;
    }

    void Reset() noexcept
    {
        _drawScratch.reset();
        _vertexShader.reset();
        _pixelShader.reset();
        _inputLayout.reset();
        _constantBuffer.reset();
        _vertexBuffer.reset();
        _rasterizer.reset();
        _depthState.reset();
        _blendState.reset();
        _deviceIdentity = nullptr;
    }

    [[nodiscard]] TraceDrawList& DrawScratch() noexcept
    {
        return *_drawScratch;
    }

    [[nodiscard]] HRESULT Render(ID3D11DeviceContext* context, float width, float height, const TraceDrawList& list) noexcept
    {
        if (! context)
        {
            return E_POINTER;
        }
        const uint32_t totalVertices = list.Count();
        if (! _vertexBuffer || width <= 0.0f || height <= 0.0f || totalVertices < 3)
        {
            return S_OK;
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT result = context->Map(_constantBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(result))
        {
            return result;
        }
        auto* constants          = static_cast<TraceConstants*>(mapped.pData);
        constants->targetSize[0] = width;
        constants->targetSize[1] = height;
        constants->targetSize[2] = 0.0f;
        constants->targetSize[3] = 0.0f;
        context->Unmap(_constantBuffer.get(), 0);

        const UINT stride          = sizeof(TraceVertex);
        const UINT offset          = 0;
        ID3D11Buffer* vb           = _vertexBuffer.get();
        ID3D11Buffer* cb           = _constantBuffer.get();
        const float blendFactor[4] = {};
        context->IASetInputLayout(_inputLayout.get());
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        context->VSSetShader(_vertexShader.get(), nullptr, 0);
        context->PSSetShader(_pixelShader.get(), nullptr, 0);
        context->VSSetConstantBuffers(0, 1, &cb);
        context->RSSetState(_rasterizer.get());
        context->OMSetDepthStencilState(_depthState.get(), 0);
        context->OMSetBlendState(_blendState.get(), blendFactor, 0xffffffff);

        // Flush cleanly in multiple-of-3 vertex chunks so no triangle straddles batches.
        constexpr uint32_t maxChunk = (kTraceGpuBatchVertices / 3U) * 3U;
        for (uint32_t start = 0; start < totalVertices; start += maxChunk)
        {
            const uint32_t count = std::min(maxChunk, totalVertices - start);
            const uint32_t drawN = (count / 3U) * 3U;
            if (drawN == 0)
            {
                break;
            }
            result = context->Map(_vertexBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
            if (FAILED(result))
            {
                return result;
            }
            std::memcpy(mapped.pData, list.Data() + start, sizeof(TraceVertex) * drawN);
            context->Unmap(_vertexBuffer.get(), 0);
            context->Draw(drawN, 0);
        }
        return S_OK;
    }

private:
    ID3D11Device* _deviceIdentity = nullptr;
    std::unique_ptr<TraceDrawList> _drawScratch;
    wil::com_ptr_nothrow<ID3D11VertexShader> _vertexShader;
    wil::com_ptr_nothrow<ID3D11PixelShader> _pixelShader;
    wil::com_ptr_nothrow<ID3D11InputLayout> _inputLayout;
    wil::com_ptr_nothrow<ID3D11Buffer> _constantBuffer;
    wil::com_ptr_nothrow<ID3D11Buffer> _vertexBuffer;
    wil::com_ptr_nothrow<ID3D11RasterizerState> _rasterizer;
    wil::com_ptr_nothrow<ID3D11DepthStencilState> _depthState;
    wil::com_ptr_nothrow<ID3D11BlendState> _blendState;
};

SRWLOCK g_traceGpuLock = SRWLOCK_INIT;
LogTraceGpuResources g_traceResources;
uint32_t g_traceUsers = 0;
} // namespace

void TraceDrawList::PushTriangle(const TraceVertex& v0, const TraceVertex& v1, const TraceVertex& v2) noexcept
{
    if (_count + 3U > kTraceMaxVertices)
    {
        return;
    }
    _vertices[_count++] = v0;
    _vertices[_count++] = v1;
    _vertices[_count++] = v2;
}

void TraceDrawList::AddQuad(float x, float y, float width, float height, float r, float g, float b, float a) noexcept
{
    if (width <= 0.0f || height <= 0.0f || a <= 0.0f || _count + 6U > kTraceMaxVertices)
    {
        return;
    }
    const TraceVertex tl{x, y, r, g, b, a, 1.0f, 2.0f};
    const TraceVertex tr{x + width, y, r, g, b, a, 1.0f, 2.0f};
    const TraceVertex bl{x, y + height, r, g, b, a, 1.0f, 2.0f};
    const TraceVertex br{x + width, y + height, r, g, b, a, 1.0f, 2.0f};
    PushTriangle(tl, tr, bl);
    PushTriangle(bl, tr, br);
}

void TraceDrawList::AddLevelPointer(float tipX, float tipY, float width, float halfHeight, float r, float g, float b, float a) noexcept
{
    if (a <= 0.0f || width <= 1.0f || halfHeight <= 0.5f || _count + 12U > kTraceMaxVertices)
    {
        return;
    }
    const float notchX = tipX + width * 0.76f;
    const float tailX  = tipX + width;
    const TraceVertex tip{tipX, tipY, r, g, b, a, 1.0f, 2.0f};
    const TraceVertex topWing{tailX, tipY - halfHeight, r, g, b, a, 1.0f, 2.0f};
    const TraceVertex notch{notchX, tipY, r, g, b, a, 1.0f, 2.0f};
    const TraceVertex botWing{tailX, tipY + halfHeight, r, g, b, a, 1.0f, 2.0f};
    PushTriangle(tip, topWing, notch);
    PushTriangle(tip, notch, botWing);

    // Subtle luminous inner dart core toward bright white so overlapping lines stay clearly distinguishable
    const float ir    = r * 0.45f + 0.55f;
    const float ig    = g * 0.45f + 0.55f;
    const float ib    = b * 0.45f + 0.55f;
    const float ia    = std::clamp(a * 0.90f, 0.0f, 1.0f);
    const float iTipX = tipX + width * 0.20f;
    const float iTail = tipX + width * 0.74f;
    const float iNch  = tipX + width * 0.62f;
    const float iHH   = halfHeight * 0.46f;
    const TraceVertex cTip{iTipX, tipY, ir, ig, ib, ia, 1.0f, 2.0f};
    const TraceVertex cTop{iTail, tipY - iHH, ir, ig, ib, ia, 1.0f, 2.0f};
    const TraceVertex cNch{iNch, tipY, ir, ig, ib, ia, 1.0f, 2.0f};
    const TraceVertex cBot{iTail, tipY + iHH, ir, ig, ib, ia, 1.0f, 2.0f};
    PushTriangle(cTip, cTop, cNch);
    PushTriangle(cTip, cNch, cBot);
}

void TraceDrawList::AddLineRibbonAndFill(const float* xs,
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
                                         bool drawFill) noexcept
{
    if (! xs || ! ys || pointCount < 2)
    {
        return;
    }
    if (drawFill && fillA > 0.002f)
    {
        for (uint32_t i = 0; i + 1 < pointCount; ++i)
        {
            const float x0 = xs[i];
            const float y0 = ys[i];
            const float x1 = xs[i + 1];
            const float y1 = ys[i + 1];
            if (x1 < x0)
            {
                continue;
            }
            const TraceVertex top0{x0, y0, fillR, fillG, fillB, fillA, 1.0f, 0.0f};
            const TraceVertex top1{x1, y1, fillR, fillG, fillB, fillA, 1.0f, 0.0f};
            const TraceVertex bot0{x0, baselineY, fillR, fillG, fillB, fillA, 0.0f, 0.0f};
            const TraceVertex bot1{x1, baselineY, fillR, fillG, fillB, fillA, 0.0f, 0.0f};
            PushTriangle(top0, top1, bot0);
            PushTriangle(bot0, top1, bot1);
        }
    }

    if (lineA <= 0.002f || halfStrokeWidth <= 0.05f)
    {
        return;
    }

    const float hw = std::max(0.75f, halfStrokeWidth);
    for (uint32_t i = 0; i + 1 < pointCount; ++i)
    {
        const float dx  = xs[i + 1] - xs[i];
        const float dy  = ys[i + 1] - ys[i];
        const float len = std::hypot(dx, dy);
        if (len < 1e-4f)
        {
            continue;
        }
        const float nx = (-dy / len) * hw;
        const float ny = (dx / len) * hw;

        const TraceVertex a0{xs[i] - nx, ys[i] - ny, lineR, lineG, lineB, lineA, -1.0f, 1.0f};
        const TraceVertex b0{xs[i] + nx, ys[i] + ny, lineR, lineG, lineB, lineA, 1.0f, 1.0f};
        const TraceVertex a1{xs[i + 1] - nx, ys[i + 1] - ny, lineR, lineG, lineB, lineA, -1.0f, 1.0f};
        const TraceVertex b1{xs[i + 1] + nx, ys[i + 1] + ny, lineR, lineG, lineB, lineA, 1.0f, 1.0f};
        PushTriangle(a0, b0, a1);
        PushTriangle(a1, b0, b1);
    }
}

float LogTraceTimeNormalizedX(double ageSeconds, double windowSeconds, double kneeSeconds) noexcept
{
    if (! std::isfinite(ageSeconds) || ageSeconds <= 0.0)
    {
        return 1.0f;
    }
    const double win  = std::max(1.0, windowSeconds);
    const double knee = std::max(0.1, kneeSeconds);
    if (ageSeconds >= win)
    {
        return 0.0f;
    }
    const double denom = std::log1p(win / knee);
    if (denom <= 1e-9)
    {
        return 1.0f;
    }
    const double u = 1.0 - std::log1p(ageSeconds / knee) / denom;
    return std::clamp(static_cast<float>(u), 0.0f, 1.0f);
}

void ComputeMonotoneCubicTangents(const float* xs, const float* ys, float* tangents, uint32_t count) noexcept
{
    if (! xs || ! ys || ! tangents || count == 0)
    {
        return;
    }
    if (count == 1)
    {
        tangents[0] = 0.0f;
        return;
    }
    auto secant = [&](uint32_t k) noexcept -> float
    {
        const float dx = std::max(xs[k + 1] - xs[k], 1e-5f);
        return (ys[k + 1] - ys[k]) / dx;
    };
    tangents[0] = secant(0);
    for (uint32_t k = 1; k + 1 < count; ++k)
    {
        const float dPrev = secant(k - 1);
        const float dNext = secant(k);
        if (dPrev * dNext <= 0.0f)
        {
            tangents[k] = 0.0f;
        }
        else
        {
            tangents[k] = 0.5f * (dPrev + dNext);
        }
    }
    tangents[count - 1] = secant(count - 2);

    // Fritsch-Carlson overshoot clamping
    for (uint32_t k = 0; k + 1 < count; ++k)
    {
        const float d = secant(k);
        if (std::fabs(d) < 1e-7f)
        {
            tangents[k]     = 0.0f;
            tangents[k + 1] = 0.0f;
            continue;
        }
        const float alpha = tangents[k] / d;
        const float beta  = tangents[k + 1] / d;
        const float norm2 = alpha * alpha + beta * beta;
        if (norm2 > 9.0f)
        {
            const float tau = 3.0f / std::sqrt(norm2);
            tangents[k]     = tau * alpha * d;
            tangents[k + 1] = tau * beta * d;
        }
    }
}

float EvaluateMonotoneHermite(float x0, float y0, float m0, float x1, float y1, float m1, float x) noexcept
{
    const float h = x1 - x0;
    if (h <= 1e-6f)
    {
        return y1;
    }
    const float t   = std::clamp((x - x0) / h, 0.0f, 1.0f);
    const float t2  = t * t;
    const float t3  = t2 * t;
    const float h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
    const float h10 = t3 - 2.0f * t2 + t;
    const float h01 = -2.0f * t3 + 3.0f * t2;
    const float h11 = t3 - t2;
    return h00 * y0 + h10 * h * m0 + h01 * y1 + h11 * h * m1;
}

uint32_t BuildLogTimeGridTicks(double windowSeconds, double* agesOut, bool* isMajorOut, uint32_t capacity) noexcept
{
    if (! agesOut || capacity == 0)
    {
        return 0;
    }
    const double win = std::max(1.0, windowSeconds);
    uint32_t count   = 0;
    for (double decade = 1.0; decade < win && count < capacity; decade *= 10.0)
    {
        for (uint32_t mult = 1; mult <= 9 && count < capacity; ++mult)
        {
            const double age = decade * static_cast<double>(mult);
            if (age >= win)
            {
                return count;
            }
            agesOut[count] = age;
            if (isMajorOut)
            {
                isMajorOut[count] = (mult == 1);
            }
            ++count;
        }
    }
    return count;
}

uint32_t EvaluateStableLogSpline(const float* rawX,
                                 const float* rawY,
                                 uint32_t rawCount,
                                 float minY,
                                 float maxY,
                                 float* tangentsScratch,
                                 float* evalXOut,
                                 float* evalYOut,
                                 uint32_t maxEvalPoints) noexcept
{
    if (! rawX || ! rawY || ! tangentsScratch || ! evalXOut || ! evalYOut || rawCount < 2 || maxEvalPoints < 2)
    {
        return 0;
    }
    if (rawCount >= maxEvalPoints)
    {
        // Emit as many knots verbatim as fit without uniform X resampling or peak averaging.
        const uint32_t step = (rawCount + maxEvalPoints - 1U) / maxEvalPoints;
        uint32_t out        = 0;
        for (uint32_t i = 0; i + 1 < rawCount && out + 1 < maxEvalPoints; i += step)
        {
            evalXOut[out] = rawX[i];
            evalYOut[out] = std::clamp(rawY[i], minY, maxY);
            ++out;
        }
        evalXOut[out] = rawX[rawCount - 1];
        evalYOut[out] = std::clamp(rawY[rawCount - 1], minY, maxY);
        return out + 1U;
    }

    ComputeMonotoneCubicTangents(rawX, rawY, tangentsScratch, rawCount);

    uint32_t evalCount = 0;
    for (uint32_t k = 0; k + 1 < rawCount; ++k)
    {
        const uint32_t remainingKnots = rawCount - k;
        const uint32_t room           = (maxEvalPoints > evalCount) ? (maxEvalPoints - evalCount) : 0U;
        if (room == 0U)
        {
            break;
        }
        evalXOut[evalCount] = rawX[k];
        evalYOut[evalCount] = std::clamp(rawY[k], minY, maxY);
        ++evalCount;

        const float dx    = rawX[k + 1] - rawX[k];
        uint32_t interior = 0;
        if (dx >= 10.0f)
        {
            interior = 3;
        }
        else if (dx >= 3.5f)
        {
            interior = 1;
        }
        const uint32_t spareSlots = (maxEvalPoints > evalCount + (remainingKnots - 1U)) ? (maxEvalPoints - evalCount - (remainingKnots - 1U)) : 0U;
        interior                  = std::min(interior, spareSlots);
        for (uint32_t s = 1; s <= interior; ++s)
        {
            const float t       = static_cast<float>(s) / static_cast<float>(interior + 1U);
            const float x       = rawX[k] + dx * t;
            const float y       = EvaluateMonotoneHermite(rawX[k], rawY[k], tangentsScratch[k], rawX[k + 1], rawY[k + 1], tangentsScratch[k + 1], x);
            evalXOut[evalCount] = x;
            evalYOut[evalCount] = std::clamp(y, minY, maxY);
            ++evalCount;
        }
    }
    if (evalCount < maxEvalPoints)
    {
        evalXOut[evalCount] = rawX[rawCount - 1];
        evalYOut[evalCount] = std::clamp(rawY[rawCount - 1], minY, maxY);
        ++evalCount;
    }
    return evalCount;
}

HRESULT LogTraceGpuAcquire(ID3D11Device* device) noexcept
{
    AcquireSRWLockExclusive(&g_traceGpuLock);
    const HRESULT result = g_traceResources.Initialize(device);
    if (SUCCEEDED(result))
    {
        ++g_traceUsers;
    }
    ReleaseSRWLockExclusive(&g_traceGpuLock);
    return result;
}

void LogTraceGpuRelease() noexcept
{
    AcquireSRWLockExclusive(&g_traceGpuLock);
    if (g_traceUsers > 0)
    {
        --g_traceUsers;
        if (g_traceUsers == 0)
        {
            g_traceResources.Reset();
        }
    }
    ReleaseSRWLockExclusive(&g_traceGpuLock);
}

TraceDrawList& LogTraceDrawScratch() noexcept
{
    return g_traceResources.DrawScratch();
}

HRESULT LogTraceGpuRender(ID3D11DeviceContext* context, float width, float height, const TraceDrawList& list) noexcept
{
    AcquireSRWLockShared(&g_traceGpuLock);
    const HRESULT result = g_traceResources.Render(context, width, height, list);
    ReleaseSRWLockShared(&g_traceGpuLock);
    return result;
}
