#include "ViewerGpu.h"

#include "ViewerPixelShader.h"
#include "ViewerVertexShader.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <dwrite.h>
#include <new>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#include <wil/resource.h>
#pragma warning(pop)

namespace
{
constexpr float kGlyphEmSize            = 40.0f;
constexpr uint32_t kStaticGlyphFirst    = 32;
constexpr uint32_t kStaticGlyphLast     = 126;
constexpr uint32_t kStaticGlyphCount    = kStaticGlyphLast - kStaticGlyphFirst + 1;
constexpr wchar_t kStaticExtraGlyphs[]  = {0x00B0, 0x00B7, 0x25B2, 0x25B8, 0x25BC, 0x25BE};
constexpr uint32_t kStaticExtraCount    = static_cast<uint32_t>(sizeof(kStaticExtraGlyphs) / sizeof(kStaticExtraGlyphs[0]));
constexpr uint32_t kStaticReservedCount = kStaticGlyphCount + kStaticExtraCount;
constexpr uint32_t kMissingGlyph        = 0xFFFFFFFFu;

SRWLOCK g_gpuLock = SRWLOCK_INIT;
ViewerGpuResources g_resources;
uint32_t g_users = 0;
#if defined(ENABLE_TESTS)
std::atomic<uint32_t> g_liveResourceSets{0};
std::atomic<bool> g_failNextInitializationForTest{false};
std::atomic<uint32_t> g_uploadCellCount{0};
std::atomic<uint64_t> g_uploadBytes{0};
std::atomic<uint32_t> g_fontSessionCount{0};
std::atomic<uint32_t> g_livePreparationFonts{0};
std::atomic<bool> g_failNextGlyphPreparationForTest{false};
#endif

[[nodiscard]] HRESULT CreateViewerFontFace(IDWriteFactory& factory, wil::com_ptr_nothrow<IDWriteFontFace>& face) noexcept
{
    face.reset();
    wil::com_ptr_nothrow<IDWriteFontCollection> collection;
    HRESULT result = factory.GetSystemFontCollection(collection.put(), FALSE);
    if (FAILED(result))
    {
        return result;
    }
    constexpr const wchar_t* families[] = {L"Bahnschrift", L"Segoe UI", L"Arial"};
    for (const wchar_t* familyName : families)
    {
        UINT32 familyIndex = 0;
        BOOL exists        = FALSE;
        result             = collection->FindFamilyName(familyName, &familyIndex, &exists);
        if (FAILED(result) || ! exists)
        {
            continue;
        }
        wil::com_ptr_nothrow<IDWriteFontFamily> family;
        result = collection->GetFontFamily(familyIndex, family.put());
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IDWriteFont> font;
        result = family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STRETCH_CONDENSED, DWRITE_FONT_STYLE_NORMAL, font.put());
        if (FAILED(result))
        {
            continue;
        }
        result = font->CreateFontFace(face.put());
        if (SUCCEEDED(result))
        {
            return S_OK;
        }
    }
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
struct DirectWriteSession final
{
    wil::unique_hmodule module;
    wil::com_ptr_nothrow<IDWriteFactory> factory;
    wil::com_ptr_nothrow<IDWriteFontFace> face;
};
#pragma warning(pop)

[[nodiscard]] HRESULT OpenDirectWrite(DirectWriteSession& session) noexcept
{
    session.module.reset(LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (! session.module)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    using DWriteCreateFactoryFn = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
    const auto createFactory =
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
        reinterpret_cast<DWriteCreateFactoryFn>(GetProcAddress(session.module.get(), "DWriteCreateFactory"));
    if (! createFactory)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    HRESULT result = createFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(session.factory.put()));
    if (FAILED(result))
    {
        return result;
    }
    result = CreateViewerFontFace(*session.factory, session.face);
#if defined(ENABLE_TESTS)
    if (SUCCEEDED(result))
        g_fontSessionCount.fetch_add(1, std::memory_order_relaxed);
#endif
    return result;
}

void ClearGlyphCell(uint8_t* atlasPixels, uint32_t atlasX, uint32_t atlasY) noexcept
{
    for (uint32_t row = 0; row < kViewerGlyphCell; ++row)
        std::memset(atlasPixels + static_cast<size_t>(atlasY + row) * kViewerAtlasSize + atlasX, 0, kViewerGlyphCell);
}

[[nodiscard]] bool RasterizeTriangleGlyph(
    wchar_t character, uint32_t atlasX, uint32_t atlasY, uint8_t* atlasPixels, float& advance, bool replaceExisting) noexcept
{
    int direction = -1;
    switch (character)
    {
        case 0x25B2: direction = 0; break; // ▲ up
        case 0x25BC: direction = 1; break; // ▼ down
        case 0x25B8: direction = 2; break; // ▸ right
        case 0x25BE: direction = 3; break; // ▾ small down
        default: return false;
    }
    if (replaceExisting)
        ClearGlyphCell(atlasPixels, atlasX, atlasY);
    const float halfCell = static_cast<float>(kViewerGlyphCell) * 0.5f;
    const float size     = (direction == 3) ? 8.5f : 10.5f;
    for (uint32_t y = 0; y < kViewerGlyphCell; ++y)
    {
        for (uint32_t x = 0; x < kViewerGlyphCell; ++x)
        {
            const float px = static_cast<float>(x) + 0.5f - halfCell;
            const float py = static_cast<float>(y) + 0.5f - (halfCell + 2.0f);
            float dist     = 1.0f;
            if (direction == 0) // up
            {
                const float ty = (py + size * 0.7f) / (size * 1.4f);
                if (ty >= 0.0f && ty <= 1.0f)
                {
                    const float halfW = size * 0.85f * ty;
                    dist              = std::max(std::abs(px) - halfW, std::max(-py - size * 0.7f, py - size * 0.7f));
                }
            }
            else if (direction == 1 || direction == 3) // down
            {
                const float ty = (size * 0.7f - py) / (size * 1.4f);
                if (ty >= 0.0f && ty <= 1.0f)
                {
                    const float halfW = size * 0.85f * ty;
                    dist              = std::max(std::abs(px) - halfW, std::max(-py - size * 0.7f, py - size * 0.7f));
                }
            }
            else // right
            {
                const float tx = (size * 0.65f - px) / (size * 1.3f);
                if (tx >= 0.0f && tx <= 1.0f)
                {
                    const float halfH = size * 0.75f * tx;
                    dist              = std::max(std::abs(py) - halfH, std::max(-px - size * 0.65f, px - size * 0.65f));
                }
            }
            if (dist < 0.75f)
            {
                const float cov                                                              = std::clamp(0.5f - dist, 0.0f, 1.0f);
                atlasPixels[static_cast<size_t>(atlasY + y) * kViewerAtlasSize + atlasX + x] = static_cast<uint8_t>(cov * 255.0f + 0.5f);
            }
        }
    }
    advance = 0.56f;
    return true;
}

[[nodiscard]] HRESULT RasterizeIntoAtlas(IDWriteFactory& factory,
                                         IDWriteFontFace& face,
                                         wchar_t character,
                                         uint32_t atlasX,
                                         uint32_t atlasY,
                                         uint8_t* atlasPixels,
                                         float& advance,
                                         bool replaceExisting = false) noexcept
{
    if (RasterizeTriangleGlyph(character, atlasX, atlasY, atlasPixels, advance, replaceExisting))
    {
        return S_OK;
    }
    const UINT32 codePoint = static_cast<UINT32>(character);
    UINT16 glyphIndex      = 0;
    HRESULT result         = face.GetGlyphIndices(&codePoint, 1, &glyphIndex);
    if (FAILED(result))
    {
        return result;
    }
    if (glyphIndex == 0)
    {
        if (replaceExisting)
            ClearGlyphCell(atlasPixels, atlasX, atlasY);
        advance = 0.35f;
        return S_OK;
    }
    DWRITE_GLYPH_METRICS glyphMetrics{};
    result = face.GetDesignGlyphMetrics(&glyphIndex, 1, &glyphMetrics, FALSE);
    if (FAILED(result))
    {
        return result;
    }
    DWRITE_FONT_METRICS fontMetrics{};
    face.GetMetrics(&fontMetrics);
    if (fontMetrics.designUnitsPerEm == 0)
    {
        return E_UNEXPECTED;
    }
    const float designScale  = kGlyphEmSize / static_cast<float>(fontMetrics.designUnitsPerEm);
    const float pixelAdvance = static_cast<float>(glyphMetrics.advanceWidth) * designScale;
    advance                  = pixelAdvance / static_cast<float>(kViewerGlyphCell);
    const float baselineX    = 4.0f - static_cast<float>(glyphMetrics.leftSideBearing) * designScale;
    const float capHeight    = static_cast<float>(fontMetrics.capHeight) * designScale;
    const float descent      = static_cast<float>(fontMetrics.descent) * designScale;
    const float baselineY    = (static_cast<float>(kViewerGlyphCell) - capHeight - descent) * 0.5f + capHeight;
    const DWRITE_GLYPH_RUN run{&face, kGlyphEmSize, 1, &glyphIndex, &pixelAdvance, nullptr, FALSE, 0};
    wil::com_ptr_nothrow<IDWriteGlyphRunAnalysis> analysis;
    result = factory.CreateGlyphRunAnalysis(
        &run, 1.0f, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL, baselineX, baselineY, analysis.put());
    if (FAILED(result))
    {
        return result;
    }
    RECT bounds{};
    result = analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_CLEARTYPE_3x1, &bounds);
    if (FAILED(result))
    {
        return result;
    }
    bounds.left   = std::max(bounds.left, 0L);
    bounds.top    = std::max(bounds.top, 0L);
    bounds.right  = std::min(bounds.right, static_cast<LONG>(kViewerGlyphCell));
    bounds.bottom = std::min(bounds.bottom, static_cast<LONG>(kViewerGlyphCell));
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top)
    {
        if (replaceExisting)
            ClearGlyphCell(atlasPixels, atlasX, atlasY);
        return S_OK;
    }
    const uint32_t width  = static_cast<uint32_t>(bounds.right - bounds.left);
    const uint32_t height = static_cast<uint32_t>(bounds.bottom - bounds.top);
    std::array<uint8_t, kViewerGlyphCell * kViewerGlyphCell * 3> scratch{};
    const uint32_t required = width * height * 3U;
    result                  = analysis->CreateAlphaTexture(DWRITE_TEXTURE_CLEARTYPE_3x1, &bounds, scratch.data(), required);
    if (FAILED(result))
    {
        return result;
    }
    // Every fallible font operation has finished. The old cell remains valid on failure.
    if (replaceExisting)
        ClearGlyphCell(atlasPixels, atlasX, atlasY);
    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            const size_t source     = (static_cast<size_t>(y) * width + x) * 3U;
            const uint32_t coverage = static_cast<uint32_t>(scratch[source]) + scratch[source + 1U] + scratch[source + 2U];
            const size_t destination =
                static_cast<size_t>(atlasY + static_cast<uint32_t>(bounds.top) + y) * kViewerAtlasSize + atlasX + static_cast<uint32_t>(bounds.left) + x;
            atlasPixels[destination] = static_cast<uint8_t>((coverage + 1U) / 3U);
        }
    }
    return S_OK;
}
} // namespace

ViewerGpuResources::~ViewerGpuResources()
{
    Reset();
}

HRESULT ViewerGpuResources::Initialize(ID3D11Device* device) noexcept
{
    if (! device)
    {
        return E_POINTER;
    }
    if (_instanceBuffer)
    {
        return _deviceIdentity == device ? S_OK : E_UNEXPECTED;
    }

    const auto cleanup = wil::scope_exit([this]() noexcept
    {
        if (! _instanceBuffer)
            Reset();
    });
    HRESULT result     = BuildStaticAtlas();
    if (FAILED(result))
    {
        return result;
    }

#if defined(ENABLE_TESTS)
    // Cold-only private test fault, after the CPU allocation and raster work, before committing GPU resources.
    if (g_failNextInitializationForTest.exchange(false, std::memory_order_relaxed))
        return E_OUTOFMEMORY;
#endif
    auto scratch = std::unique_ptr<ViewerDrawList>{new (std::nothrow) ViewerDrawList};
    if (! scratch)
        return E_OUTOFMEMORY;

    wil::com_ptr_nothrow<ID3D11VertexShader> vertexShader;
    result = device->CreateVertexShader(g_ViewerVertexShader, sizeof(g_ViewerVertexShader), nullptr, vertexShader.put());
    if (FAILED(result))
    {
        return result;
    }
    wil::com_ptr_nothrow<ID3D11PixelShader> pixelShader;
    result = device->CreatePixelShader(g_ViewerPixelShader, sizeof(g_ViewerPixelShader), nullptr, pixelShader.put());
    if (FAILED(result))
    {
        return result;
    }

    constexpr D3D11_INPUT_ELEMENT_DESC layout[] = {
        {"RECT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1},
    };
    wil::com_ptr_nothrow<ID3D11InputLayout> inputLayout;
    result = device->CreateInputLayout(layout, 4, g_ViewerVertexShader, sizeof(g_ViewerVertexShader), inputLayout.put());
    if (FAILED(result))
    {
        return result;
    }

    D3D11_BUFFER_DESC constantDescription{};
    constantDescription.ByteWidth      = sizeof(ViewerConstants);
    constantDescription.Usage          = D3D11_USAGE_DYNAMIC;
    constantDescription.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
    constantDescription.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    wil::com_ptr_nothrow<ID3D11Buffer> constantBuffer;
    result = device->CreateBuffer(&constantDescription, nullptr, constantBuffer.put());
    if (FAILED(result))
    {
        return result;
    }

    D3D11_BUFFER_DESC instanceDescription{};
    instanceDescription.ByteWidth      = sizeof(ViewerQuadInstance) * kViewerGpuBatchQuads;
    instanceDescription.Usage          = D3D11_USAGE_DYNAMIC;
    instanceDescription.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
    instanceDescription.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    wil::com_ptr_nothrow<ID3D11Buffer> instanceBuffer;
    result = device->CreateBuffer(&instanceDescription, nullptr, instanceBuffer.put());
    if (FAILED(result))
    {
        return result;
    }

    D3D11_TEXTURE2D_DESC atlasDescription{};
    atlasDescription.Width            = kViewerAtlasSize;
    atlasDescription.Height           = kViewerAtlasSize;
    atlasDescription.MipLevels        = 1;
    atlasDescription.ArraySize        = 1;
    atlasDescription.Format           = DXGI_FORMAT_R8_UNORM;
    atlasDescription.SampleDesc.Count = 1;
    atlasDescription.Usage            = D3D11_USAGE_DEFAULT;
    atlasDescription.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA atlasData{};
    atlasData.pSysMem     = _atlasPixels.get();
    atlasData.SysMemPitch = kViewerAtlasSize;
    wil::com_ptr_nothrow<ID3D11Texture2D> atlas;
    result = device->CreateTexture2D(&atlasDescription, &atlasData, atlas.put());
    if (FAILED(result))
    {
        return result;
    }
    wil::com_ptr_nothrow<ID3D11ShaderResourceView> atlasView;
    result = device->CreateShaderResourceView(atlas.get(), nullptr, atlasView.put());
    if (FAILED(result))
    {
        return result;
    }

    D3D11_SAMPLER_DESC samplerDescription{};
    samplerDescription.Filter   = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    samplerDescription.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.MaxLOD   = D3D11_FLOAT32_MAX;
    wil::com_ptr_nothrow<ID3D11SamplerState> sampler;
    result = device->CreateSamplerState(&samplerDescription, sampler.put());
    if (FAILED(result))
    {
        return result;
    }

    D3D11_RASTERIZER_DESC rasterizerDescription{};
    rasterizerDescription.FillMode        = D3D11_FILL_SOLID;
    rasterizerDescription.CullMode        = D3D11_CULL_NONE;
    rasterizerDescription.DepthClipEnable = TRUE;
    wil::com_ptr_nothrow<ID3D11RasterizerState> rasterizer;
    result = device->CreateRasterizerState(&rasterizerDescription, rasterizer.put());
    if (FAILED(result))
    {
        return result;
    }

    D3D11_DEPTH_STENCIL_DESC depthDescription{};
    depthDescription.DepthEnable    = FALSE;
    depthDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depthDescription.DepthFunc      = D3D11_COMPARISON_ALWAYS;
    wil::com_ptr_nothrow<ID3D11DepthStencilState> depthState;
    result = device->CreateDepthStencilState(&depthDescription, depthState.put());
    if (FAILED(result))
    {
        return result;
    }

    D3D11_BLEND_DESC blendDescription{};
    D3D11_RENDER_TARGET_BLEND_DESC& target = blendDescription.RenderTarget[0];
    target.BlendEnable                     = TRUE;
    target.SrcBlend                        = D3D11_BLEND_SRC_ALPHA;
    target.DestBlend                       = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp                         = D3D11_BLEND_OP_ADD;
    target.SrcBlendAlpha                   = D3D11_BLEND_ONE;
    target.DestBlendAlpha                  = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOpAlpha                    = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask           = D3D11_COLOR_WRITE_ENABLE_ALL;
    wil::com_ptr_nothrow<ID3D11BlendState> blendState;
    result = device->CreateBlendState(&blendDescription, blendState.put());
    if (FAILED(result))
    {
        return result;
    }

    ResetGpuResources();
    _drawScratch    = std::move(scratch);
    _deviceIdentity = device;
    _vertexShader   = std::move(vertexShader);
    _pixelShader    = std::move(pixelShader);
    _inputLayout    = std::move(inputLayout);
    _constantBuffer = std::move(constantBuffer);
    _instanceBuffer = std::move(instanceBuffer);
    _atlas          = std::move(atlas);
    _atlasView      = std::move(atlasView);
    _sampler        = std::move(sampler);
    _rasterizer     = std::move(rasterizer);
    _depthState     = std::move(depthState);
    _blendState     = std::move(blendState);
    _dirtyGlyphs.reset();
#if defined(ENABLE_TESTS)
    g_liveResourceSets.fetch_add(1, std::memory_order_relaxed);
#endif
    return S_OK;
}

void ViewerGpuResources::Reset() noexcept
{
    ReleasePreparationFonts();
    ResetGpuResources();
    _atlasPixels.reset();
    _drawScratch.reset();
    _glyphCount = 0;
    _dirtyGlyphs.reset();
}

void ViewerGpuResources::ResetGpuResources() noexcept
{
#if defined(ENABLE_TESTS)
    const bool hadResources = _instanceBuffer != nullptr;
#endif
    _vertexShader.reset();
    _pixelShader.reset();
    _inputLayout.reset();
    _constantBuffer.reset();
    _instanceBuffer.reset();
    _atlas.reset();
    _atlasView.reset();
    _sampler.reset();
    _rasterizer.reset();
    _depthState.reset();
    _blendState.reset();
    _deviceIdentity = nullptr;
#if defined(ENABLE_TESTS)
    if (hadResources)
    {
        g_liveResourceSets.fetch_sub(1, std::memory_order_relaxed);
    }
#endif
}

HRESULT ViewerGpuResources::BuildStaticAtlas() noexcept
{
    if (! _atlasPixels)
    {
        _atlasPixels.reset(static_cast<uint8_t*>(VirtualAlloc(nullptr, kViewerAtlasSize * kViewerAtlasSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
        if (! _atlasPixels)
            return HRESULT_FROM_WIN32(GetLastError());
    }
    else
        std::memset(_atlasPixels.get(), 0, kViewerAtlasSize * kViewerAtlasSize);
    _glyphCharacters.fill(0);
    _glyphAdvances.fill(0.0f);
    _glyphCount    = 0;
    _dynamicCursor = kStaticReservedCount;
    DirectWriteSession session;
    HRESULT result = OpenDirectWrite(session);
    if (FAILED(result))
    {
        return result;
    }
    for (uint32_t character = kStaticGlyphFirst; character <= kStaticGlyphLast; ++character)
    {
        const uint32_t slot   = _glyphCount;
        const uint32_t atlasX = (slot % kViewerGlyphColumns) * kViewerGlyphCell;
        const uint32_t atlasY = (slot / kViewerGlyphColumns) * kViewerGlyphCell;
        float advance         = 0.5f;
        result = RasterizeIntoAtlas(*session.factory, *session.face, static_cast<wchar_t>(character), atlasX, atlasY, _atlasPixels.get(), advance);
        if (FAILED(result))
        {
            return result;
        }
        _glyphCharacters[slot] = static_cast<wchar_t>(character);
        _glyphAdvances[slot]   = advance;
        ++_glyphCount;
    }
    for (uint32_t extra = 0; extra < kStaticExtraCount; ++extra)
    {
        const uint32_t slot   = _glyphCount;
        const uint32_t atlasX = (slot % kViewerGlyphColumns) * kViewerGlyphCell;
        const uint32_t atlasY = (slot / kViewerGlyphColumns) * kViewerGlyphCell;
        float advance         = 0.5f;
        result                = RasterizeIntoAtlas(*session.factory, *session.face, kStaticExtraGlyphs[extra], atlasX, atlasY, _atlasPixels.get(), advance);
        if (FAILED(result))
        {
            return result;
        }
        _glyphCharacters[slot] = kStaticExtraGlyphs[extra];
        _glyphAdvances[slot]   = advance;
        ++_glyphCount;
    }
    _dynamicCursor = _glyphCount;
    _dirtyGlyphs.reset(); // Initial texture creation already uploads the complete static atlas.
    return S_OK;
}

uint32_t ViewerGpuResources::FindGlyph(wchar_t character) const noexcept
{
    if (character >= static_cast<wchar_t>(kStaticGlyphFirst) && character <= static_cast<wchar_t>(kStaticGlyphLast))
    {
        return static_cast<uint32_t>(character) - kStaticGlyphFirst;
    }
    for (uint32_t index = kStaticGlyphCount; index < _glyphCount; ++index)
    {
        if (_glyphCharacters[index] == character)
        {
            return index;
        }
    }
    return kMissingGlyph;
}

HRESULT ViewerGpuResources::EnsureGlyphs(const wchar_t* text, uint32_t characters) noexcept
{
    if (! text && characters != 0)
    {
        return E_POINTER;
    }
    bool missing = false;
    for (uint32_t index = 0; index < characters; ++index)
    {
        const wchar_t character = text[index];
        if (character == L'\0')
        {
            break;
        }
        if (character == L'\n' || character == L'\r')
        {
            continue;
        }
        if (FindGlyph(character) == kMissingGlyph)
        {
            missing = true;
            break;
        }
    }
    if (! missing)
    {
        return S_OK;
    }

    HRESULT result = S_OK;
    if (! _preparationFontFace)
    {
        DirectWriteSession session;
        result = OpenDirectWrite(session);
        if (FAILED(result))
            return result;
        _preparationFontModule  = std::move(session.module);
        _preparationFontFactory = std::move(session.factory);
        _preparationFontFace    = std::move(session.face);
#if defined(ENABLE_TESTS)
        g_livePreparationFonts.fetch_add(1, std::memory_order_relaxed);
#endif
    }
    for (uint32_t index = 0; index < characters; ++index)
    {
        const wchar_t character = text[index];
        if (character == L'\0')
        {
            break;
        }
        if (character == L'\n' || character == L'\r' || FindGlyph(character) != kMissingGlyph)
        {
            continue;
        }
        const uint32_t slot   = _dynamicCursor < kViewerGlyphCapacity ? _dynamicCursor : kStaticReservedCount;
        const uint32_t atlasX = (slot % kViewerGlyphColumns) * kViewerGlyphCell;
        const uint32_t atlasY = (slot / kViewerGlyphColumns) * kViewerGlyphCell;
        float advance         = 0.5f;
#if defined(ENABLE_TESTS)
        // Fail after selecting a cell and acquiring the font owners, before committing any replacement.
        if (g_failNextGlyphPreparationForTest.exchange(false, std::memory_order_relaxed))
            return E_OUTOFMEMORY;
#endif
        result =
            RasterizeIntoAtlas(*_preparationFontFactory, *_preparationFontFace, character, atlasX, atlasY, _atlasPixels.get(), advance, slot < _glyphCount);
        if (FAILED(result))
        {
            return result;
        }
        _dynamicCursor         = slot + 1U;
        _glyphCharacters[slot] = character;
        _glyphAdvances[slot]   = advance;
        if (slot >= _glyphCount)
        {
            _glyphCount = slot + 1;
        }
        else
        {
            ++_evictionEpoch;
        }
        _dirtyGlyphs.set(slot);
    }
    return S_OK;
}

float ViewerGpuResources::MeasureText(const wchar_t* text, uint32_t characters, float height) const noexcept
{
    if (! text || height <= 0.0f)
    {
        return 0.0f;
    }
    float width = 0.0f;
    for (uint32_t index = 0; index < characters; ++index)
    {
        const wchar_t character = text[index];
        if (character == L'\0')
        {
            break;
        }
        const uint32_t slot = FindGlyph(character);
        const float advance = slot == kMissingGlyph ? 0.45f : _glyphAdvances[slot];
        width += advance * height;
    }
    return width;
}

HRESULT ViewerGpuResources::AppendText(
    ViewerDrawList& list, float x, float y, float height, float red, float green, float blue, float alpha, const wchar_t* text, uint32_t characters) noexcept
{
    if (! text || height <= 0.0f)
    {
        return S_OK;
    }
    float pen                = x;
    const float inverseAtlas = 1.0f / static_cast<float>(kViewerAtlasSize);
    const float cell         = static_cast<float>(kViewerGlyphCell) * inverseAtlas;
    for (uint32_t index = 0; index < characters; ++index)
    {
        const wchar_t character = text[index];
        if (character == L'\0')
        {
            break;
        }
        const uint32_t slot = FindGlyph(character);
        const float advance = (slot == kMissingGlyph ? 0.45f : _glyphAdvances[slot]) * height;
        if (slot != kMissingGlyph)
        {
            const float u0 = static_cast<float>(slot % kViewerGlyphColumns) * cell;
            const float v0 = static_cast<float>(slot / kViewerGlyphColumns) * cell;
            if (! list.Add(ViewerQuadKindGlyph, pen, y, height, height, red, green, blue, alpha, 0.0f, 0.0f, u0, v0, u0 + cell, v0 + cell))
            {
                return S_OK;
            }
        }
        pen += advance;
    }
    return S_OK;
}

void ViewerGpuResources::ReleasePreparationFonts() noexcept
{
#if defined(ENABLE_TESTS)
    const bool hadFonts = _preparationFontFace != nullptr;
#endif
    _preparationFontFace.reset();
    _preparationFontFactory.reset();
    _preparationFontModule.reset();
#if defined(ENABLE_TESTS)
    if (hadFonts)
        g_livePreparationFonts.fetch_sub(1, std::memory_order_relaxed);
#endif
}

void ViewerGpuResources::UploadDirtyGlyphs() noexcept
{
    if (_dirtyGlyphs.none() || ! _atlas || ! _deviceIdentity)
    {
        return;
    }
    wil::com_ptr_nothrow<ID3D11DeviceContext> context;
    _deviceIdentity->GetImmediateContext(context.put());
    if (! context)
    {
        return;
    }
    for (uint32_t slot = 0; slot < kViewerGlyphCapacity; ++slot)
    {
        if (! _dirtyGlyphs.test(slot))
            continue;
        const uint32_t x = (slot % kViewerGlyphColumns) * kViewerGlyphCell;
        const uint32_t y = (slot / kViewerGlyphColumns) * kViewerGlyphCell;
        const D3D11_BOX box{x, y, 0, x + kViewerGlyphCell, y + kViewerGlyphCell, 1};
        context->UpdateSubresource(_atlas.get(), 0, &box, _atlasPixels.get() + y * kViewerAtlasSize + x, kViewerAtlasSize, 0);
#if defined(ENABLE_TESTS)
        g_uploadCellCount.fetch_add(1, std::memory_order_relaxed);
        g_uploadBytes.fetch_add(kViewerGlyphCell * kViewerGlyphCell, std::memory_order_relaxed);
#endif
    }
    _dirtyGlyphs.reset();
}

HRESULT ViewerGpuResources::Render(ID3D11DeviceContext* context, float width, float height, const ViewerDrawList& list) noexcept
{
    if (! context)
    {
        return E_POINTER;
    }
    if (! _instanceBuffer || width <= 0.0f || height <= 0.0f || list.Count() == 0)
    {
        return S_OK;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    HRESULT result = context->Map(_constantBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(result))
    {
        return result;
    }
    auto* constants          = static_cast<ViewerConstants*>(mapped.pData);
    constants->targetSize[0] = width;
    constants->targetSize[1] = height;
    constants->targetSize[2] = 0.0f;
    constants->targetSize[3] = 0.0f;
    context->Unmap(_constantBuffer.get(), 0);

    const UINT stride                   = sizeof(ViewerQuadInstance);
    const UINT offset                   = 0;
    ID3D11Buffer* instanceBuffer        = _instanceBuffer.get();
    ID3D11Buffer* constantBuffer        = _constantBuffer.get();
    ID3D11ShaderResourceView* atlasView = _atlasView.get();
    ID3D11SamplerState* sampler         = _sampler.get();
    const float blendFactor[4]          = {};
    context->IASetInputLayout(_inputLayout.get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetVertexBuffers(0, 1, &instanceBuffer, &stride, &offset);
    context->VSSetShader(_vertexShader.get(), nullptr, 0);
    context->PSSetShader(_pixelShader.get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, &constantBuffer);
    context->PSSetShaderResources(0, 1, &atlasView);
    context->PSSetSamplers(0, 1, &sampler);
    context->RSSetState(_rasterizer.get());
    context->OMSetDepthStencilState(_depthState.get(), 0);
    context->OMSetBlendState(_blendState.get(), blendFactor, 0xffffffff);

    const uint32_t totalQuads = list.Count();
    for (uint32_t quadOffset = 0; quadOffset < totalQuads; quadOffset += kViewerGpuBatchQuads)
    {
        const uint32_t batchCount = std::min(kViewerGpuBatchQuads, totalQuads - quadOffset);
        result                    = context->Map(_instanceBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(result))
        {
            return result;
        }
        std::memcpy(mapped.pData, list.Data() + quadOffset, sizeof(ViewerQuadInstance) * batchCount);
        context->Unmap(_instanceBuffer.get(), 0);
        context->DrawInstanced(6, batchCount, 0, 0);
    }
    return S_OK;
}

HRESULT ViewerGpuAcquire(ID3D11Device* device, bool alreadyHeld) noexcept
{
    const auto guard     = wil::AcquireSRWLockExclusive(&g_gpuLock);
    const HRESULT result = g_resources.Initialize(device);
    if (SUCCEEDED(result))
    {
        if (alreadyHeld)
            return S_FALSE;
        ++g_users;
    }
    return result;
}

void ViewerGpuRelease() noexcept
{
    AcquireSRWLockExclusive(&g_gpuLock);
    if (g_users > 0)
    {
        --g_users;
        if (g_users == 0)
        {
            g_resources.Reset();
        }
    }
    ReleaseSRWLockExclusive(&g_gpuLock);
}

ViewerGpuResources* ViewerGpuGet() noexcept
{
    return g_users > 0 ? &g_resources : nullptr;
}

#if defined(ENABLE_TESTS)
uint32_t ViewerGpuCpuAtlasBytes() noexcept
{
    AcquireSRWLockShared(&g_gpuLock);
    const uint32_t bytes = g_resources.CpuAtlasBytes();
    ReleaseSRWLockShared(&g_gpuLock);
    return bytes;
}

uint32_t ViewerGpuResourceSetCount() noexcept
{
    return g_liveResourceSets.load(std::memory_order_relaxed);
}

uint32_t ViewerGpuUploadCellCount() noexcept
{
    return g_uploadCellCount.load(std::memory_order_relaxed);
}

uint64_t ViewerGpuUploadBytes() noexcept
{
    return g_uploadBytes.load(std::memory_order_relaxed);
}

uint32_t ViewerGpuFontSessionCount() noexcept
{
    return g_fontSessionCount.load(std::memory_order_relaxed);
}

uint32_t ViewerGpuLivePreparationFonts() noexcept
{
    return g_livePreparationFonts.load(std::memory_order_relaxed);
}

void ViewerGpuFailNextGlyphPreparationForTest() noexcept
{
    g_failNextGlyphPreparationForTest.store(true, std::memory_order_relaxed);
}

void ViewerGpuFailNextInitializationForTest() noexcept
{
    g_failNextInitializationForTest.store(true, std::memory_order_relaxed);
}
#endif
