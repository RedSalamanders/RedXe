#define REDXE_PLUGIN_EXPORTS
#include "PlugInterfaces/FactoryImpl.h"
#include "PlugInterfaces/Widget.h"

#include "DeskClock.Tests.Contract.h"
#include "DeskClockBackgroundPixelShader.h"
#include "DeskClockBackgroundVertexShader.h"
#include "DeskClockPixelShader.h"
#include "DeskClockVertexShader.h"
#include "SettingsCursor.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <dwrite.h>
#include <limits>
#include <memory>
#include <new>
#include <string_view>
#include <utility>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#include <wil/resource.h>
#pragma warning(pop)

namespace
{
constexpr char kPluginId[]     = "builtin.desk-clock";
constexpr char kWidgetTypeId[] = "desk-clock";
constexpr char kSettingsSchema[] =
    R"json({"type":"object","additionalProperties":false,"properties":{"flipDurationMilliseconds":{"type":"integer","minimum":250,"maximum":800},"cardColor":{"type":"string","pattern":"^#[0-9A-Fa-f]{6}$"},"digitColor":{"type":"string","pattern":"^#[0-9A-Fa-f]{6}$"},"dateColor":{"type":"string","pattern":"^#[0-9A-Fa-f]{6}$"}}})json";
constexpr char kSettingsDefaults[] = R"json({"flipDurationMilliseconds":420,"cardColor":"#FF3B43","digitColor":"#FFFFFF","dateColor":"#D8D8D8"})json";
constexpr RedXePluginSettingsContract kSettingsContract{
    sizeof(RedXePluginSettingsContract),
    kSettingsSchema,
    sizeof(kSettingsSchema) - 1,
    kSettingsDefaults,
    sizeof(kSettingsDefaults) - 1,
};

constexpr std::array kMetadata{
    RedXePluginMetadata{
        sizeof(RedXePluginMetadata),
        kPluginId,
        L"Desk Clock",
        L"A clean local-time split-flap clock with a synchronized Direct3D 11 transition.",
        L"RedXe",
        L"1.0.0",
        RedXePluginCapabilityWidgetProvider,
    },
};

constexpr std::array kWidgetTypes{
    RedXeWidgetTypeDescriptor{
        sizeof(RedXeWidgetTypeDescriptor),
        kWidgetTypeId,
        L"Desk Clock",
        L"A scheduled 24-hour split-flap clock with seconds and an invariant-English date.",
        1600.0f,
        600.0f,
        320.0f,
        120.0f,
        RedXeWidgetFlagNone,
    },
};

struct DeskClockConfiguration final
{
    uint32_t flipDurationMilliseconds = 420;
    // Host-resolved dashboard background from RedXeFactoryOptions, never a settings member of this plugin.
    uint32_t backgroundColor = kRedXeDefaultBackgroundColor & 0x00FFFFFFu;
    uint32_t cardColor       = 0xFF3B43;
    uint32_t digitColor      = 0xFFFFFF;
    uint32_t dateColor       = 0xD8D8D8;
};

enum ConfigurationMember : uint32_t
{
    ConfigurationDuration = 1U << 0U,
    ConfigurationCard     = 1U << 1U,
    ConfigurationDigit    = 1U << 2U,
    ConfigurationDate     = 1U << 3U,
};

inline constexpr uint32_t kAllConfigurationMembers = (1U << 4U) - 1U;
inline constexpr uint32_t kDateGlyphCapacity       = 10;
inline constexpr uint32_t kNoGlyph                 = std::numeric_limits<uint32_t>::max();
inline constexpr uint32_t kTimeGlyphCount          = 10;
inline constexpr uint32_t kDateDigitOffset         = kTimeGlyphCount;
inline constexpr uint32_t kDateGlyphCount          = 62;
inline constexpr uint32_t kGlyphCount              = kDateDigitOffset + kDateGlyphCount;
inline constexpr uint32_t kGlyphAtlasSize          = 1024;

// The atlas is rasterized once at a fixed em size and then scaled to whatever the tile is, so the glyphs are almost
// always minified: a time cell is 192x288 while the on-screen glyph is 152x254 at the design size and smaller on
// every tile below it. A single-level texture has nothing to minify from, so the sampler drops texels and the digits
// stair-step. A short mip chain gives it filtered levels to fetch.
//
// The chain is deliberately short. Cells are packed edge to edge, so a deep chain would bleed neighbouring glyphs
// into each other; three levels bound the widest fetch to four source texels, which stays inside the blank margin
// every rasterized glyph leaves inside its cell.
inline constexpr uint32_t kGlyphAtlasMipLevels = 3;

[[nodiscard]] constexpr uint32_t GlyphAtlasLevelSize(uint32_t level) noexcept
{
    return kGlyphAtlasSize >> level;
}

[[nodiscard]] constexpr uint32_t GlyphAtlasLevelBytes(uint32_t level) noexcept
{
    return GlyphAtlasLevelSize(level) * GlyphAtlasLevelSize(level);
}

[[nodiscard]] constexpr uint32_t GlyphAtlasLevelOffset(uint32_t level) noexcept
{
    uint32_t offset = 0;
    for (uint32_t index = 0; index < level; ++index)
    {
        offset += GlyphAtlasLevelBytes(index);
    }
    return offset;
}

inline constexpr uint32_t kGlyphAtlasBytes = GlyphAtlasLevelOffset(kGlyphAtlasMipLevels);
static_assert(kGlyphAtlasBytes == 1024U * 1024U + 512U * 512U + 256U * 256U);
inline constexpr uint32_t kTimeCellWidth   = 192;
inline constexpr uint32_t kTimeCellHeight  = 288;
inline constexpr uint32_t kTimeCellColumns = 5;
inline constexpr uint32_t kDateCellSize    = 64;
inline constexpr uint32_t kDateCellColumns = 16;
inline constexpr uint32_t kDateAtlasTop    = 640;
inline constexpr float kTimeFontEmSize     = 270.0f;
inline constexpr float kDateFontEmSize     = 64.0f;

// Atlas resolution tiers.
//
// Every cell, em size, and offset scales by the tier, so normalized atlas coordinates are identical across tiers and
// the shader needs only the atlas edge length. Mips cover the case where the widget is drawn smaller than the atlas;
// a second tier covers the case where it is drawn larger, which mips cannot fix because the detail was never
// rasterized. Two tiers span every viewport the dashboard can give a widget, from a quarter tile to a full 4K client.
inline constexpr uint32_t kGlyphAtlasMaxScale = 2;

[[nodiscard]] constexpr uint32_t GlyphAtlasBytesForScale(uint32_t scale) noexcept
{
    uint32_t bytes = 0;
    for (uint32_t level = 0; level < kGlyphAtlasMipLevels; ++level)
    {
        const uint32_t size = (kGlyphAtlasSize * scale) >> level;
        bytes += size * size;
    }
    return bytes;
}

[[nodiscard]] constexpr uint32_t GlyphAtlasLevelSizeForScale(uint32_t level, uint32_t scale) noexcept
{
    return (kGlyphAtlasSize * scale) >> level;
}

[[nodiscard]] constexpr uint32_t GlyphAtlasLevelOffsetForScale(uint32_t level, uint32_t scale) noexcept
{
    uint32_t offset = 0;
    for (uint32_t index = 0; index < level; ++index)
    {
        const uint32_t size = GlyphAtlasLevelSizeForScale(index, scale);
        offset += size * size;
    }
    return offset;
}

inline constexpr uint32_t kGlyphAtlasMaximumBytes = GlyphAtlasBytesForScale(kGlyphAtlasMaxScale);
static_assert(GlyphAtlasBytesForScale(1) == kGlyphAtlasBytes);
// Tier 1 stays at 1.31 MiB of R8 coverage; tier 2 reaches 5.25 MiB and is only built for a widget drawn that large.
static_assert(kGlyphAtlasMaximumBytes < 6U * 1024U * 1024U);

// Smallest tier whose time cell can hold the glyph height the host is about to draw. Derived from the same layout
// arithmetic the vertex shader uses: the drawn glyph is 0.82 of a 310-unit card at the composition scale.
[[nodiscard]] inline uint32_t SelectGlyphAtlasScale(uint32_t targetWidth, uint32_t targetHeight) noexcept
{
    if (targetWidth == 0 || targetHeight == 0)
    {
        return 1;
    }
    const float compositionScale   = std::min(static_cast<float>(targetWidth) / 1450.0f, static_cast<float>(targetHeight) / 600.0f);
    const float requiredCellHeight = 0.82f * 310.0f * compositionScale;
    uint32_t scale                 = 1;
    while (scale < kGlyphAtlasMaxScale && static_cast<float>(kTimeCellHeight * scale) < requiredCellHeight)
    {
        ++scale;
    }
    return scale;
}
inline constexpr float kDateBaselineX = 4.0f;

#if defined(ENABLE_TESTS)
std::atomic<uint32_t> gTargetSizeChangeCount{0};
std::atomic<uint32_t> gLiveLargeAtlasCount{0};
std::atomic<uint32_t> gLiveProviderCount{0};
std::atomic<uint32_t> gLiveWidgetCount{0};
std::atomic<uint32_t> gLiveDeviceResourceSetCount{0};
std::atomic<uint64_t> gTimeSampleCount{0};
std::atomic<uint64_t> gConstantUploadCount{0};
std::atomic<uint64_t> gDrawCallCount{0};
std::atomic<uint64_t> gScheduleQueryCount{0};
std::atomic<uint64_t> gTypographyBuildCount{0};
std::atomic<uint64_t> gTestTime{0};
#endif

[[nodiscard]] uint32_t ConfigurationMemberForKey(std::string_view key) noexcept
{
    if (key == "flipDurationMilliseconds")
    {
        return ConfigurationDuration;
    }
    if (key == "cardColor")
    {
        return ConfigurationCard;
    }
    if (key == "digitColor")
    {
        return ConfigurationDigit;
    }
    if (key == "dateColor")
    {
        return ConfigurationDate;
    }
    return 0;
}

[[nodiscard]] bool ParseSettingsObject(RedXeSettingsCursor& cursor, DeskClockConfiguration& configuration) noexcept
{
    if (! cursor.Consume('{'))
    {
        return false;
    }
    DeskClockConfiguration parsed{};
    uint32_t seen = 0;
    for (;;)
    {
        std::string_view key;
        if (! cursor.ReadString(key) || ! cursor.Consume(':'))
        {
            return false;
        }
        const uint32_t member = ConfigurationMemberForKey(key);
        if (member == 0 || (seen & member) != 0)
        {
            return false;
        }
        seen |= member;

        uint32_t number = 0;
        std::string_view text;
        switch (member)
        {
            case ConfigurationDuration:
                if (! cursor.ReadUnsigned(number) || number < 250 || number > 800)
                {
                    return false;
                }
                parsed.flipDurationMilliseconds = number;
                break;
            case ConfigurationCard:
                if (! cursor.ReadString(text) || ! RedXeParseHexColor(text, parsed.cardColor))
                {
                    return false;
                }
                break;
            case ConfigurationDigit:
                if (! cursor.ReadString(text) || ! RedXeParseHexColor(text, parsed.digitColor))
                {
                    return false;
                }
                break;
            case ConfigurationDate:
                if (! cursor.ReadString(text) || ! RedXeParseHexColor(text, parsed.dateColor))
                {
                    return false;
                }
                break;
            default: return false;
        }

        if (cursor.Consume('}'))
        {
            break;
        }
        if (! cursor.Consume(','))
        {
            return false;
        }
    }
    if (seen != kAllConfigurationMembers)
    {
        return false;
    }
    configuration = parsed;
    return true;
}

[[nodiscard]] bool ParseNormalizedConfiguration(std::string_view json, DeskClockConfiguration& configuration) noexcept
{
    RedXeSettingsCursor cursor(json);
    if (! cursor.Consume('{'))
    {
        return false;
    }
    constexpr uint32_t pluginSeen   = 1U << 0U;
    constexpr uint32_t instanceSeen = 1U << 1U;
    uint32_t seen                   = 0;
    DeskClockConfiguration parsed{};
    for (;;)
    {
        std::string_view key;
        if (! cursor.ReadString(key) || ! cursor.Consume(':'))
        {
            return false;
        }
        if (key == "plugin")
        {
            if ((seen & pluginSeen) != 0 || ! cursor.Consume('{') || ! cursor.Consume('}'))
            {
                return false;
            }
            seen |= pluginSeen;
        }
        else if (key == "instance")
        {
            if ((seen & instanceSeen) != 0 || ! ParseSettingsObject(cursor, parsed))
            {
                return false;
            }
            seen |= instanceSeen;
        }
        else
        {
            return false;
        }
        if (cursor.Consume('}'))
        {
            break;
        }
        if (! cursor.Consume(','))
        {
            return false;
        }
    }
    if (seen != (pluginSeen | instanceSeen) || ! cursor.AtEnd())
    {
        return false;
    }
    configuration = parsed;
    return true;
}

[[nodiscard]] HRESULT ReadFactoryConfiguration(const RedXeFactoryOptions* options, DeskClockConfiguration& configuration) noexcept
{
    configuration = DeskClockConfiguration{};
    if (! options)
    {
        return S_OK;
    }
    if (options->sizeBytes != sizeof(RedXeFactoryOptions))
    {
        return E_INVALIDARG;
    }
    configuration.backgroundColor = RedXeBackgroundRgb(options);
    const char* json              = options->configurationJsonUtf8;
    const uint32_t bytes          = options->configurationBytes;
    if (! json && bytes == 0)
    {
        return S_OK;
    }
    if (! json || bytes == 0 || bytes > kRedXeMaximumFactoryConfigurationBytes)
    {
        return E_INVALIDARG;
    }
    DeskClockConfiguration parsed{};
    const std::string_view text(json, bytes);
    if (! ParseNormalizedConfiguration(text, parsed))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    parsed.backgroundColor = configuration.backgroundColor;
    configuration          = parsed;
    return S_OK;
}

[[nodiscard]] std::array<float, 4> ColorToFloat(uint32_t color) noexcept
{
    constexpr float scale = 1.0f / 255.0f;
    return {
        static_cast<float>((color >> 16U) & 0xFFU) * scale,
        static_cast<float>((color >> 8U) & 0xFFU) * scale,
        static_cast<float>(color & 0xFFU) * scale,
        1.0f,
    };
}

struct alignas(16) DeskClockConstants final
{
    float targetSize[4];
    float layout[4];
    float metrics[4];
    float backgroundColor[4];
    float cardColor[4];
    float digitColor[4];
    float dateColor[4];
    uint32_t oldDigits0[4];
    uint32_t oldDigits1[4];
    uint32_t targetDigits0[4];
    uint32_t targetDigits1[4];
    uint32_t state[4];
    float animation[4];
    uint32_t oldDate0[4];
    uint32_t oldDate1[4];
    uint32_t oldDate2[4];
    uint32_t targetDate0[4];
    uint32_t targetDate1[4];
    uint32_t targetDate2[4];
    float oldDatePositions0[4];
    float oldDatePositions1[4];
    float oldDatePositions2[4];
    float targetDatePositions0[4];
    float targetDatePositions1[4];
    float targetDatePositions2[4];
};

static_assert(sizeof(DeskClockConstants) == 400);
static_assert(sizeof(DeskClockConstants) <= 512);

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
struct GlyphAtlasBuildResult final
{
    std::unique_ptr<std::uint8_t[]> pixels;
    std::array<float, kDateGlyphCount> dateAdvances{};
    float dateSpaceAdvance = 0.0f;
    uint32_t scale         = 1;
};
#pragma warning(pop)

[[nodiscard]] HRESULT CreateClockFontFace(IDWriteFactory& factory, wil::com_ptr_nothrow<IDWriteFontFace>& face) noexcept
{
    wil::com_ptr_nothrow<IDWriteFontCollection> collection;
    HRESULT result = factory.GetSystemFontCollection(collection.put(), FALSE);
    if (FAILED(result))
    {
        return result;
    }

    constexpr std::array<const wchar_t*, 2> families{L"Bahnschrift", L"Arial"};
    for (const wchar_t* familyName : families)
    {
        UINT32 familyIndex = 0;
        BOOL exists        = FALSE;
        result             = collection->FindFamilyName(familyName, &familyIndex, &exists);
        if (FAILED(result))
        {
            return result;
        }
        if (! exists)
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
            return result;
        }
        result = font->CreateFontFace(face.put());
        if (SUCCEEDED(result))
        {
            return S_OK;
        }
    }
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

[[nodiscard]] HRESULT ReadGlyphMetrics(IDWriteFontFace& face, wchar_t character, DWRITE_GLYPH_METRICS& metrics, UINT16& glyphIndex) noexcept
{
    const UINT32 codePoint = static_cast<UINT32>(character);
    HRESULT result         = face.GetGlyphIndices(&codePoint, 1, &glyphIndex);
    if (FAILED(result))
    {
        return result;
    }
    if (glyphIndex == 0)
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    return face.GetDesignGlyphMetrics(&glyphIndex, 1, &metrics, FALSE);
}

[[nodiscard]] HRESULT RasterizeGlyph(IDWriteFactory& factory,
                                     IDWriteFontFace& face,
                                     wchar_t character,
                                     float fontEmSize,
                                     uint32_t cellWidth,
                                     uint32_t cellHeight,
                                     uint32_t atlasX,
                                     uint32_t atlasY,
                                     bool fixedDateOrigin,
                                     std::uint8_t* atlasPixels,
                                     uint32_t atlasStride,
                                     std::uint8_t* scratch,
                                     uint32_t scratchBytes) noexcept
{
    if (! atlasPixels || ! scratch || atlasStride == 0 || atlasX + cellWidth > atlasStride || atlasY + cellHeight > atlasStride)
    {
        return E_INVALIDARG;
    }

    UINT16 glyphIndex = 0;
    DWRITE_GLYPH_METRICS glyphMetrics{};
    HRESULT result = ReadGlyphMetrics(face, character, glyphMetrics, glyphIndex);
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

    const float designScale = fontEmSize / static_cast<float>(fontMetrics.designUnitsPerEm);
    const float advance     = static_cast<float>(glyphMetrics.advanceWidth) * designScale;
    const float inkWidth =
        static_cast<float>(static_cast<std::int64_t>(glyphMetrics.advanceWidth) - glyphMetrics.leftSideBearing - glyphMetrics.rightSideBearing) * designScale;
    const float baselineX =
        fixedDateOrigin ? kDateBaselineX : (static_cast<float>(cellWidth) - inkWidth) * 0.5f - static_cast<float>(glyphMetrics.leftSideBearing) * designScale;
    const float descent   = fixedDateOrigin ? static_cast<float>(fontMetrics.descent) * designScale : 0.0f;
    const float capHeight = static_cast<float>(fontMetrics.capHeight) * designScale;
    const float baselineY = (static_cast<float>(cellHeight) - capHeight - descent) * 0.5f + capHeight;

    const DWRITE_GLYPH_RUN run{
        &face,
        fontEmSize,
        1,
        &glyphIndex,
        &advance,
        nullptr,
        FALSE,
        0,
    };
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
    if (bounds.left < 0 || bounds.top < 0 || bounds.right > static_cast<LONG>(cellWidth) || bounds.bottom > static_cast<LONG>(cellHeight) ||
        bounds.right <= bounds.left || bounds.bottom <= bounds.top)
    {
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }
    const uint32_t width         = static_cast<uint32_t>(bounds.right - bounds.left);
    const uint32_t height        = static_cast<uint32_t>(bounds.bottom - bounds.top);
    const uint64_t requiredBytes = static_cast<uint64_t>(width) * height * 3U;
    if (requiredBytes > scratchBytes)
    {
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }
    result = analysis->CreateAlphaTexture(DWRITE_TEXTURE_CLEARTYPE_3x1, &bounds, scratch, static_cast<UINT32>(requiredBytes));
    if (FAILED(result))
    {
        return result;
    }

    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            const size_t source     = (static_cast<size_t>(y) * width + x) * 3U;
            const uint32_t coverage = static_cast<uint32_t>(scratch[source]) + scratch[source + 1U] + scratch[source + 2U];
            const size_t destination =
                static_cast<size_t>(atlasY + static_cast<uint32_t>(bounds.top) + y) * atlasStride + atlasX + static_cast<uint32_t>(bounds.left) + x;
            atlasPixels[destination] = static_cast<std::uint8_t>((coverage + 1U) / 3U);
        }
    }
    return S_OK;
}

[[nodiscard]] HRESULT BuildGlyphAtlas(GlyphAtlasBuildResult& atlas, uint32_t scale) noexcept
{
    if (scale == 0 || scale > kGlyphAtlasMaxScale)
    {
        return E_INVALIDARG;
    }
    const uint32_t atlasStride    = kGlyphAtlasSize * scale;
    const uint32_t timeCellWidth  = kTimeCellWidth * scale;
    const uint32_t timeCellHeight = kTimeCellHeight * scale;
    const uint32_t dateCellSize   = kDateCellSize * scale;
    const uint32_t dateAtlasTop   = kDateAtlasTop * scale;
    const float timeEmSize        = kTimeFontEmSize * static_cast<float>(scale);
    const float dateEmSize        = kDateFontEmSize * static_cast<float>(scale);

    GlyphAtlasBuildResult built{};
    built.scale = scale;
    built.pixels.reset(new (std::nothrow) std::uint8_t[GlyphAtlasBytesForScale(scale)]{});
    const uint32_t scratchBytes = timeCellWidth * timeCellHeight * 3U;
    std::unique_ptr<std::uint8_t[]> scratch(new (std::nothrow) std::uint8_t[scratchBytes]);
    if (! built.pixels || ! scratch)
    {
        return E_OUTOFMEMORY;
    }

    wil::unique_hmodule directWrite{LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (! directWrite)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    using DWriteCreateFactoryFn = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
    const auto createFactory =
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
        reinterpret_cast<DWriteCreateFactoryFn>(GetProcAddress(directWrite.get(), "DWriteCreateFactory"));
    if (! createFactory)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    wil::com_ptr_nothrow<IDWriteFactory> factory;
    HRESULT result = createFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(factory.put()));
    if (FAILED(result))
    {
        return result;
    }
    wil::com_ptr_nothrow<IDWriteFontFace> face;
    result = CreateClockFontFace(*factory, face);
    if (FAILED(result))
    {
        return result;
    }

    for (uint32_t digit = 0; digit < kTimeGlyphCount; ++digit)
    {
        const uint32_t atlasX = (digit % kTimeCellColumns) * timeCellWidth;
        const uint32_t atlasY = (digit / kTimeCellColumns) * timeCellHeight;
        result                = RasterizeGlyph(*factory,
                                               *face,
                                               static_cast<wchar_t>(L'0' + digit),
                                               timeEmSize,
                                               timeCellWidth,
                                               timeCellHeight,
                                               atlasX,
                                               atlasY,
                                               false,
                                               built.pixels.get(),
                                               atlasStride,
                                               scratch.get(),
                                               scratchBytes);
        if (FAILED(result))
        {
            return result;
        }
    }

    constexpr std::wstring_view dateCharacters = L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    static_assert(dateCharacters.size() == kDateGlyphCount);
    DWRITE_FONT_METRICS fontMetrics{};
    face->GetMetrics(&fontMetrics);
    if (fontMetrics.designUnitsPerEm == 0)
    {
        return E_UNEXPECTED;
    }
    const float inverseEm = 1.0f / static_cast<float>(fontMetrics.designUnitsPerEm);
    for (uint32_t index = 0; index < kDateGlyphCount; ++index)
    {
        UINT16 glyphIndex = 0;
        DWRITE_GLYPH_METRICS metrics{};
        result = ReadGlyphMetrics(*face, dateCharacters[index], metrics, glyphIndex);
        if (FAILED(result))
        {
            return result;
        }
        built.dateAdvances[index] = static_cast<float>(metrics.advanceWidth) * inverseEm;
        const uint32_t atlasX     = (index % kDateCellColumns) * dateCellSize;
        const uint32_t atlasY     = dateAtlasTop + (index / kDateCellColumns) * dateCellSize;
        result                    = RasterizeGlyph(*factory,
                                                   *face,
                                                   dateCharacters[index],
                                                   dateEmSize,
                                                   dateCellSize,
                                                   dateCellSize,
                                                   atlasX,
                                                   atlasY,
                                                   true,
                                                   built.pixels.get(),
                                                   atlasStride,
                                                   scratch.get(),
                                                   scratchBytes);
        if (FAILED(result))
        {
            return result;
        }
    }

    UINT16 spaceGlyph = 0;
    DWRITE_GLYPH_METRICS spaceMetrics{};
    result = ReadGlyphMetrics(*face, L' ', spaceMetrics, spaceGlyph);
    if (FAILED(result))
    {
        return result;
    }
    built.dateSpaceAdvance = static_cast<float>(spaceMetrics.advanceWidth) * inverseEm;

    // Box-filter the remaining levels from the rasterized coverage. Averaging coverage is the correct reduction for
    // an alpha atlas, and doing it here keeps the texture immutable and needs no device context.
    for (uint32_t level = 1; level < kGlyphAtlasMipLevels; ++level)
    {
        const uint32_t sourceSize  = GlyphAtlasLevelSizeForScale(level - 1, scale);
        const uint32_t targetSize  = GlyphAtlasLevelSizeForScale(level, scale);
        const std::uint8_t* source = built.pixels.get() + GlyphAtlasLevelOffsetForScale(level - 1, scale);
        std::uint8_t* target       = built.pixels.get() + GlyphAtlasLevelOffsetForScale(level, scale);
        for (uint32_t y = 0; y < targetSize; ++y)
        {
            const std::uint8_t* upper = source + static_cast<size_t>(y * 2U) * sourceSize;
            const std::uint8_t* lower = upper + sourceSize;
            std::uint8_t* row         = target + static_cast<size_t>(y) * targetSize;
            for (uint32_t x = 0; x < targetSize; ++x)
            {
                const uint32_t sum = static_cast<uint32_t>(upper[x * 2U]) + upper[x * 2U + 1U] + lower[x * 2U] + lower[x * 2U + 1U];
                row[x]             = static_cast<std::uint8_t>((sum + 2U) / 4U);
            }
        }
    }

    atlas = std::move(built);
#if defined(ENABLE_TESTS)
    gTypographyBuildCount.fetch_add(1, std::memory_order_relaxed);
#endif
    return S_OK;
}

// Creates the atlas texture and view for one built tier. Shared by first initialization and by a later tier change,
// so both paths produce identical resources.
[[nodiscard]] HRESULT CreateAtlasResources(ID3D11Device& device,
                                           const GlyphAtlasBuildResult& glyphAtlas,
                                           wil::com_ptr_nothrow<ID3D11Texture2D>& atlas,
                                           wil::com_ptr_nothrow<ID3D11ShaderResourceView>& atlasView) noexcept
{
    if (! glyphAtlas.pixels || glyphAtlas.scale == 0 || glyphAtlas.scale > kGlyphAtlasMaxScale)
    {
        return E_INVALIDARG;
    }
    const uint32_t atlasEdge = kGlyphAtlasSize * glyphAtlas.scale;
    D3D11_TEXTURE2D_DESC atlasDescription{};
    atlasDescription.Width            = atlasEdge;
    atlasDescription.Height           = atlasEdge;
    atlasDescription.MipLevels        = kGlyphAtlasMipLevels;
    atlasDescription.ArraySize        = 1;
    atlasDescription.Format           = DXGI_FORMAT_R8_UNORM;
    atlasDescription.SampleDesc.Count = 1;
    atlasDescription.Usage            = D3D11_USAGE_IMMUTABLE;
    atlasDescription.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    std::array<D3D11_SUBRESOURCE_DATA, kGlyphAtlasMipLevels> atlasData{};
    for (uint32_t level = 0; level < kGlyphAtlasMipLevels; ++level)
    {
        atlasData[level].pSysMem     = glyphAtlas.pixels.get() + GlyphAtlasLevelOffsetForScale(level, glyphAtlas.scale);
        atlasData[level].SysMemPitch = GlyphAtlasLevelSizeForScale(level, glyphAtlas.scale);
    }
    wil::com_ptr_nothrow<ID3D11Texture2D> created;
    HRESULT result = device.CreateTexture2D(&atlasDescription, atlasData.data(), created.put());
    if (FAILED(result))
    {
        return result;
    }
    wil::com_ptr_nothrow<ID3D11ShaderResourceView> createdView;
    result = device.CreateShaderResourceView(created.get(), nullptr, createdView.put());
    if (FAILED(result))
    {
        return result;
    }
    atlas     = std::move(created);
    atlasView = std::move(createdView);
    return S_OK;
}

class DeskClockDeviceResources final
{
public:
    ~DeskClockDeviceResources()
    {
        Reset();
    }

    [[nodiscard]] HRESULT Acquire(ID3D11Device* device) noexcept
    {
        if (! device)
        {
            return E_POINTER;
        }
        if (_deviceIdentity)
        {
            if (_deviceIdentity != device)
                return E_UNEXPECTED;
            ++_atlasUsers.front();
            return S_OK;
        }

        GlyphAtlasBuildResult glyphAtlas;
        HRESULT result = BuildGlyphAtlas(glyphAtlas, 1);
        if (FAILED(result))
        {
            return result;
        }

        wil::com_ptr_nothrow<ID3D11VertexShader> backgroundVertexShader;
        result =
            device->CreateVertexShader(g_DeskClockBackgroundVertexShader, sizeof(g_DeskClockBackgroundVertexShader), nullptr, backgroundVertexShader.put());
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<ID3D11PixelShader> backgroundPixelShader;
        result = device->CreatePixelShader(g_DeskClockBackgroundPixelShader, sizeof(g_DeskClockBackgroundPixelShader), nullptr, backgroundPixelShader.put());
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<ID3D11VertexShader> clockVertexShader;
        result = device->CreateVertexShader(g_DeskClockVertexShader, sizeof(g_DeskClockVertexShader), nullptr, clockVertexShader.put());
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<ID3D11PixelShader> clockPixelShader;
        result = device->CreatePixelShader(g_DeskClockPixelShader, sizeof(g_DeskClockPixelShader), nullptr, clockPixelShader.put());
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<ID3D11Texture2D> atlas;
        wil::com_ptr_nothrow<ID3D11ShaderResourceView> atlasView;
        result = CreateAtlasResources(*device, glyphAtlas, atlas, atlasView);
        if (FAILED(result))
        {
            return result;
        }

        D3D11_SAMPLER_DESC samplerDescription{};
        samplerDescription.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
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

        D3D11_BLEND_DESC opaqueDescription{};
        opaqueDescription.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        wil::com_ptr_nothrow<ID3D11BlendState> opaqueBlend;
        result = device->CreateBlendState(&opaqueDescription, opaqueBlend.put());
        if (FAILED(result))
        {
            return result;
        }

        D3D11_BLEND_DESC alphaDescription{};
        D3D11_RENDER_TARGET_BLEND_DESC& alphaTarget = alphaDescription.RenderTarget[0];
        alphaTarget.BlendEnable                     = TRUE;
        alphaTarget.SrcBlend                        = D3D11_BLEND_SRC_ALPHA;
        alphaTarget.DestBlend                       = D3D11_BLEND_INV_SRC_ALPHA;
        alphaTarget.BlendOp                         = D3D11_BLEND_OP_ADD;
        alphaTarget.SrcBlendAlpha                   = D3D11_BLEND_ONE;
        alphaTarget.DestBlendAlpha                  = D3D11_BLEND_INV_SRC_ALPHA;
        alphaTarget.BlendOpAlpha                    = D3D11_BLEND_OP_ADD;
        alphaTarget.RenderTargetWriteMask           = D3D11_COLOR_WRITE_ENABLE_ALL;
        wil::com_ptr_nothrow<ID3D11BlendState> alphaBlend;
        result = device->CreateBlendState(&alphaDescription, alphaBlend.put());
        if (FAILED(result))
        {
            return result;
        }

        D3D11_BUFFER_DESC constantDescription{};
        constantDescription.ByteWidth      = sizeof(DeskClockConstants);
        constantDescription.Usage          = D3D11_USAGE_DYNAMIC;
        constantDescription.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        constantDescription.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        wil::com_ptr_nothrow<ID3D11Buffer> constantBuffer;
        result = device->CreateBuffer(&constantDescription, nullptr, constantBuffer.put());
        if (FAILED(result))
        {
            return result;
        }

        _deviceIdentity         = device;
        _backgroundVertexShader = std::move(backgroundVertexShader);
        _backgroundPixelShader  = std::move(backgroundPixelShader);
        _clockVertexShader      = std::move(clockVertexShader);
        _clockPixelShader       = std::move(clockPixelShader);
        _atlas                  = std::move(atlas);
        _atlasView              = std::move(atlasView);
        _sampler                = std::move(sampler);
        _rasterizer             = std::move(rasterizer);
        _depthState             = std::move(depthState);
        _opaqueBlend            = std::move(opaqueBlend);
        _alphaBlend             = std::move(alphaBlend);
        _constantBuffer         = std::move(constantBuffer);
        _atlasScale             = glyphAtlas.scale;
        _dateAdvances           = glyphAtlas.dateAdvances;
        _dateSpaceAdvance       = glyphAtlas.dateSpaceAdvance;
        _atlasUsers.front()     = 1;
#if defined(ENABLE_TESTS)
        gLiveDeviceResourceSetCount.fetch_add(1, std::memory_order_relaxed);
#endif
        return S_OK;
    }

    [[nodiscard]] float DateAdvance(uint32_t glyph) const noexcept
    {
        if (glyph < kDateDigitOffset || glyph >= kGlyphCount)
        {
            return _dateSpaceAdvance;
        }
        return _dateAdvances[glyph - kDateDigitOffset];
    }

    [[nodiscard]] float DateSpaceAdvance() const noexcept
    {
        return _dateSpaceAdvance;
    }

    [[nodiscard]] uint32_t AtlasEdgePixels() const noexcept
    {
        return kGlyphAtlasSize * _atlasScale;
    }

    [[nodiscard]] HRESULT UpdateAtlasRequest(uint32_t previousScale, uint32_t requestedScale) noexcept
    {
        auto users = _atlasUsers;
        --users[previousScale - 1];
        ++users[requestedScale - 1];
        const HRESULT result = EnsureAtlasScale(users.back() != 0 ? kGlyphAtlasMaxScale : 1U);
        if (SUCCEEDED(result))
            _atlasUsers = users;
        return result;
    }

    void Release(uint32_t scale, const void* owner) noexcept
    {
        if (_lastOwner == owner)
            _lastOwner = nullptr;
        --_atlasUsers[scale - 1];
        // A surviving widget can reselect the tier at its next size notification. Loss only releases resources.
        if (_atlasUsers.front() == 0 && _atlasUsers.back() == 0)
            Reset();
    }

private:
    // Rebuilds the glyph atlas at a different resolution tier. Only the atlas and its derived advances change;
    // shaders, buffers, and pipeline states are untouched, so a tier change costs one rasterization and one texture.
    [[nodiscard]] HRESULT EnsureAtlasScale(uint32_t scale) noexcept
    {
        if (scale == 0 || scale > kGlyphAtlasMaxScale)
        {
            return E_INVALIDARG;
        }
        if (! _deviceIdentity || ! _atlasView)
        {
            return E_UNEXPECTED;
        }
        if (_atlasScale == scale)
        {
            return S_OK;
        }

        GlyphAtlasBuildResult glyphAtlas;
        HRESULT result = BuildGlyphAtlas(glyphAtlas, scale);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<ID3D11Texture2D> atlas;
        wil::com_ptr_nothrow<ID3D11ShaderResourceView> atlasView;
        result = CreateAtlasResources(*_deviceIdentity, glyphAtlas, atlas, atlasView);
        if (FAILED(result))
        {
            return result;
        }
        // Publish only after both the rasterization and the GPU resources succeeded, so a failure leaves the
        // previous tier fully intact and the widget keeps rendering.
        _atlas            = std::move(atlas);
        _atlasView        = std::move(atlasView);
        _dateAdvances     = glyphAtlas.dateAdvances;
        _dateSpaceAdvance = glyphAtlas.dateSpaceAdvance;
        _atlasScale       = glyphAtlas.scale;
#if defined(ENABLE_TESTS)
        if (_atlasScale == kGlyphAtlasMaxScale)
            gLiveLargeAtlasCount.fetch_add(1, std::memory_order_relaxed);
        else
            gLiveLargeAtlasCount.fetch_sub(1, std::memory_order_relaxed);
#endif
        return S_OK;
    }

    void Reset() noexcept
    {
#if defined(ENABLE_TESTS)
        if (_deviceIdentity)
        {
            gLiveDeviceResourceSetCount.fetch_sub(1, std::memory_order_relaxed);
            if (_atlasScale == kGlyphAtlasMaxScale)
                gLiveLargeAtlasCount.fetch_sub(1, std::memory_order_relaxed);
        }
#endif
        _constantBuffer.reset();
        _alphaBlend.reset();
        _opaqueBlend.reset();
        _depthState.reset();
        _rasterizer.reset();
        _sampler.reset();
        _atlasView.reset();
        _atlas.reset();
        _clockPixelShader.reset();
        _clockVertexShader.reset();
        _backgroundPixelShader.reset();
        _backgroundVertexShader.reset();
        _dateAdvances.fill(0.0f);
        _dateSpaceAdvance = 0.0f;
        _atlasScale       = 1;
        _deviceIdentity   = nullptr;
        _lastOwner        = nullptr;
        _lastVersion      = 0;
    }

public:
    [[nodiscard]] HRESULT Render(
        ID3D11DeviceContext* context, const void* owner, uint64_t version, const DeskClockConstants& constants, bool transitionActive) noexcept
    {
        if (! context || ! _constantBuffer)
        {
            return E_UNEXPECTED;
        }
        if (_lastOwner != owner || _lastVersion != version)
        {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            HRESULT result = context->Map(_constantBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
            if (FAILED(result))
            {
                return result;
            }
            std::memcpy(mapped.pData, &constants, sizeof(constants));
            context->Unmap(_constantBuffer.get(), 0);
            _lastOwner   = owner;
            _lastVersion = version;
#if defined(ENABLE_TESTS)
            gConstantUploadCount.fetch_add(1, std::memory_order_relaxed);
#endif
        }

        ID3D11Buffer* constantBuffer        = _constantBuffer.get();
        ID3D11ShaderResourceView* atlasView = _atlasView.get();
        ID3D11SamplerState* sampler         = _sampler.get();
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->RSSetState(_rasterizer.get());
        context->OMSetDepthStencilState(_depthState.get(), 0);
        context->VSSetConstantBuffers(0, 1, &constantBuffer);
        context->PSSetConstantBuffers(0, 1, &constantBuffer);
        context->PSSetShaderResources(0, 1, &atlasView);
        context->PSSetSamplers(0, 1, &sampler);

        context->OMSetBlendState(_opaqueBlend.get(), nullptr, 0xFFFFFFFFU);
        context->VSSetShader(_backgroundVertexShader.get(), nullptr, 0);
        context->PSSetShader(_backgroundPixelShader.get(), nullptr, 0);
        context->Draw(3, 0);

        context->OMSetBlendState(_alphaBlend.get(), nullptr, 0xFFFFFFFFU);
        context->VSSetShader(_clockVertexShader.get(), nullptr, 0);
        context->PSSetShader(_clockPixelShader.get(), nullptr, 0);
        context->DrawInstanced(6, transitionActive ? 46U : 40U, 0, 0);

#if defined(ENABLE_TESTS)
        gDrawCallCount.fetch_add(2, std::memory_order_relaxed);
#endif
        return S_OK;
    }

private:
    ID3D11Device* _deviceIdentity = nullptr;
    const void* _lastOwner        = nullptr;
    uint64_t _lastVersion         = 0;
    wil::com_ptr_nothrow<ID3D11VertexShader> _backgroundVertexShader;
    wil::com_ptr_nothrow<ID3D11PixelShader> _backgroundPixelShader;
    wil::com_ptr_nothrow<ID3D11VertexShader> _clockVertexShader;
    wil::com_ptr_nothrow<ID3D11PixelShader> _clockPixelShader;
    wil::com_ptr_nothrow<ID3D11Texture2D> _atlas;
    wil::com_ptr_nothrow<ID3D11ShaderResourceView> _atlasView;
    wil::com_ptr_nothrow<ID3D11SamplerState> _sampler;
    wil::com_ptr_nothrow<ID3D11RasterizerState> _rasterizer;
    wil::com_ptr_nothrow<ID3D11DepthStencilState> _depthState;
    wil::com_ptr_nothrow<ID3D11BlendState> _opaqueBlend;
    wil::com_ptr_nothrow<ID3D11BlendState> _alphaBlend;
    wil::com_ptr_nothrow<ID3D11Buffer> _constantBuffer;
    static_assert(kGlyphAtlasMaxScale == 2);
    std::array<uint32_t, kGlyphAtlasMaxScale> _atlasUsers{};
    uint32_t _atlasScale = 1;
    std::array<float, kDateGlyphCount> _dateAdvances{};
    float _dateSpaceAdvance = 0.0f;
};

#if defined(ENABLE_TESTS)
[[nodiscard]] uint64_t PackTestTime(const DeskClockTestTime& time) noexcept
{
    return (1ULL << 63U) | static_cast<uint64_t>(time.milliseconds) | (static_cast<uint64_t>(time.second) << 10U) |
           (static_cast<uint64_t>(time.minute) << 16U) | (static_cast<uint64_t>(time.hour) << 22U) | (static_cast<uint64_t>(time.day) << 27U) |
           (static_cast<uint64_t>(time.dayOfWeek) << 32U) | (static_cast<uint64_t>(time.month) << 35U) | (static_cast<uint64_t>(time.year) << 39U);
}
#endif

void ReadLocalClock(SYSTEMTIME& time, uint64_t packed) noexcept
{
#if defined(ENABLE_TESTS)
    if ((packed & (1ULL << 63U)) == 0)
    {
        GetLocalTime(&time);
    }
    else
    {
        time               = {};
        time.wMilliseconds = static_cast<WORD>(packed & 0x3FFU);
        time.wSecond       = static_cast<WORD>((packed >> 10U) & 0x3FU);
        time.wMinute       = static_cast<WORD>((packed >> 16U) & 0x3FU);
        time.wHour         = static_cast<WORD>((packed >> 22U) & 0x1FU);
        time.wDay          = static_cast<WORD>((packed >> 27U) & 0x1FU);
        time.wDayOfWeek    = static_cast<WORD>((packed >> 32U) & 0x7U);
        time.wMonth        = static_cast<WORD>((packed >> 35U) & 0xFU);
        time.wYear         = static_cast<WORD>((packed >> 39U) & 0xFFFU);
    }
    gTimeSampleCount.fetch_add(1, std::memory_order_relaxed);
#else
    (void)packed;
    GetLocalTime(&time);
#endif
}

[[nodiscard]] uint32_t DateGlyphIndex(char character) noexcept
{
    if (character >= '0' && character <= '9')
    {
        return kDateDigitOffset + static_cast<uint32_t>(character - '0');
    }
    if (character >= 'A' && character <= 'Z')
    {
        return kDateDigitOffset + 10U + static_cast<uint32_t>(character - 'A');
    }
    if (character >= 'a' && character <= 'z')
    {
        return kDateDigitOffset + 36U + static_cast<uint32_t>(character - 'a');
    }
    return kNoGlyph;
}

[[nodiscard]] std::array<uint32_t, 8> DigitsForTime(const SYSTEMTIME& time) noexcept
{
    return {
        time.wHour / 10U,
        time.wHour % 10U,
        time.wMinute / 10U,
        time.wMinute % 10U,
        time.wSecond / 10U,
        time.wSecond % 10U,
        0U,
        0U,
    };
}

[[nodiscard]] std::array<uint32_t, 12> GlyphsForDate(const SYSTEMTIME& time) noexcept
{
    constexpr std::array<std::string_view, 7> weekdays{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    constexpr std::array<std::string_view, 12> months{"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const std::string_view weekday = weekdays[std::min<size_t>(time.wDayOfWeek, weekdays.size() - 1)];
    const size_t monthIndex        = time.wMonth > 0 ? static_cast<size_t>(time.wMonth - 1) : 0;
    const std::string_view month   = months[std::min(monthIndex, months.size() - 1)];
    std::array<uint32_t, 12> glyphs{};
    glyphs.fill(kNoGlyph);
    uint32_t index    = 0;
    const auto append = [&](char character) noexcept { glyphs[index++] = DateGlyphIndex(character); };
    append(weekday[0]);
    append(weekday[1]);
    append(weekday[2]);
    ++index;
    if (time.wDay >= 10U)
    {
        append(static_cast<char>('0' + time.wDay / 10U));
    }
    append(static_cast<char>('0' + time.wDay % 10U));
    ++index;
    append(month[0]);
    append(month[1]);
    append(month[2]);
    glyphs[11] = index;
    return glyphs;
}

[[nodiscard]] float SmootherStep(float value) noexcept
{
    const float clamped = std::clamp(value, 0.0f, 1.0f);
    return clamped * clamped * clamped * (clamped * (clamped * 6.0f - 15.0f) + 10.0f);
}

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
class DeskClockWidget final
    : public RedXeComObject<DeskClockWidget, IRedXeWidget, IRedXeGpuWidget, IRedXeScheduledWidget, IRedXeRaisedWidget, IRedXeUserSettingsWidget>
{
public:
    DeskClockWidget(wil::com_ptr_nothrow<IRedXeWidgetProvider>&& providerOwner,
                    DeskClockDeviceResources& resources,
                    const DeskClockConfiguration& configuration) noexcept
        : _providerOwner(std::move(providerOwner)),
          _resources(&resources),
          _configuration(configuration),
          _backgroundColor(ColorToFloat(configuration.backgroundColor)),
          _cardColor(ColorToFloat(configuration.cardColor)),
          _digitColor(ColorToFloat(configuration.digitColor)),
          _dateColor(ColorToFloat(configuration.dateColor))
    {
        _oldDate.fill(kNoGlyph);
        _targetDate.fill(kNoGlyph);
#if defined(ENABLE_TESTS)
        gLiveWidgetCount.fetch_add(1, std::memory_order_relaxed);
#endif
    }

    ~DeskClockWidget()
    {
        OnDeviceLost();
#if defined(ENABLE_TESTS)
        gLiveWidgetCount.fetch_sub(1, std::memory_order_relaxed);
#endif
    }

    HRESULT STDMETHODCALLTYPE SetVisible(BOOL) noexcept override
    {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CollectPersistentSettings(char* jsonUtf8, uint32_t capacityBytes, uint32_t* writtenBytes) noexcept override
    {
        return RedXeCollectNoPersistentSettings(jsonUtf8, capacityBytes, writtenBytes);
    }

    HRESULT STDMETHODCALLTYPE GetRaisedExtent(RedXeRaisedExtent* extent) noexcept override
    {
        if (! extent)
        {
            return E_POINTER;
        }
        *extent = RedXeRaisedExtentHalf;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetRaised(BOOL) noexcept override
    {
        return S_OK;
    }

    void STDMETHODCALLTYPE RefreshUserSettings() noexcept override
    {
        _millisecondsUntilSample = 0.0;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceCreated(const RedXeGpuDeviceContext* context) noexcept override
    {
        if (! context)
        {
            return E_POINTER;
        }
        if (context->sizeBytes != sizeof(RedXeGpuDeviceContext))
        {
            return E_INVALIDARG;
        }
        if (! context->device)
        {
            return E_POINTER;
        }
        if (_deviceAttached)
        {
            return E_UNEXPECTED;
        }
        if (context->featureLevel < D3D_FEATURE_LEVEL_11_0 || context->targetFormat == DXGI_FORMAT_UNKNOWN)
        {
            return DXGI_ERROR_UNSUPPORTED;
        }
        const HRESULT result = _resources->Acquire(context->device);
        if (SUCCEEDED(result))
        {
            _deviceAttached = true;
        }
        return result;
    }

    void STDMETHODCALLTYPE OnDeviceLost() noexcept override
    {
        if (! _deviceAttached)
            return;
        _resources->Release(_requestedAtlasScale, this);
        _deviceAttached      = false;
        _hasTimeSample       = false;
        _transitionActive    = false;
        _changedMask         = 0;
        _requestedAtlasScale = 1;
        _atlasEdgePixels     = 0;
    }

    HRESULT STDMETHODCALLTYPE OnTargetSizeChanged(const RedXeGpuTargetSizeContext* context) noexcept override
    {
        if (! context || context->sizeBytes != sizeof(RedXeGpuTargetSizeContext))
        {
            return E_INVALIDARG;
        }
#if defined(ENABLE_TESTS)
        gTargetSizeChangeCount.fetch_add(1, std::memory_order_relaxed);
#endif
        if (! _deviceAttached)
        {
            // No device resources yet; the tier is chosen from the first size reported after OnDeviceCreated.
            return S_OK;
        }
        // Rasterizing here rather than in Render is the whole point of this callback: the glyph atlas is only
        // correct for the size it was rasterized at, and Render is the steady path.
        const uint32_t scale = SelectGlyphAtlasScale(context->widthPixels, context->heightPixels);
        const HRESULT result = _resources->UpdateAtlasRequest(_requestedAtlasScale, scale);
        if (SUCCEEDED(result))
        {
            _requestedAtlasScale = scale;
        }
        return result;
    }

    HRESULT STDMETHODCALLTYPE Render(const RedXeGpuFrameContext* context) noexcept override
    {
        if (! context)
        {
            return E_POINTER;
        }
        if (context->sizeBytes != sizeof(RedXeGpuFrameContext))
        {
            return E_INVALIDARG;
        }
        if (! context->widget || ! context->deviceContext)
        {
            return E_POINTER;
        }
        const RedXeWidgetFrameContext& frame = *context->widget;
        if (frame.sizeBytes != sizeof(RedXeWidgetFrameContext) || frame.dpi == 0 || ! std::isfinite(frame.elapsedSeconds) ||
            ! std::isfinite(frame.deltaSeconds) || frame.elapsedSeconds < 0.0f || frame.deltaSeconds < 0.0f || ! std::isfinite(context->viewport.TopLeftX) ||
            ! std::isfinite(context->viewport.TopLeftY) || ! std::isfinite(context->viewport.Width) || ! std::isfinite(context->viewport.Height) ||
            ! std::isfinite(context->viewport.MinDepth) || ! std::isfinite(context->viewport.MaxDepth) || context->viewport.Width < 0.0f ||
            context->viewport.Height < 0.0f || context->viewport.MinDepth < 0.0f || context->viewport.MaxDepth > 1.0f ||
            context->viewport.MinDepth > context->viewport.MaxDepth)
        {
            return E_INVALIDARG;
        }
        if (frame.widthPixels == 0 || frame.heightPixels == 0 || context->viewport.Width == 0.0f || context->viewport.Height == 0.0f)
        {
            return S_OK;
        }
        if (! _deviceAttached)
            return E_UNEXPECTED;

        RefreshAtlasMetrics();
#if defined(ENABLE_TESTS)
        const uint64_t testTime = gTestTime.load(std::memory_order_acquire);
#else
        constexpr uint64_t testTime = 0;
#endif
        const double deltaMilliseconds = static_cast<double>(frame.deltaSeconds) * 1000.0;
        if (! _hasTimeSample || deltaMilliseconds > 2'000.0)
        {
            SampleAndSnap(testTime);
        }
        else
        {
            AdvanceTransition(deltaMilliseconds);
            _millisecondsUntilSample -= deltaMilliseconds;
            if (_millisecondsUntilSample <= 0.0 || testTime != _sampledTestTime)
            {
                SampleAndTransition(testTime);
            }
        }
        UpdateLayout(frame);

        DeskClockConstants constants{};
        BuildConstants(frame, constants);
        return _resources->Render(context->deviceContext, this, _visualVersion, constants, _transitionActive);
    }

    HRESULT STDMETHODCALLTYPE GetNextFrameDelayMilliseconds(uint32_t* delayMilliseconds) noexcept override
    {
        if (delayMilliseconds)
        {
            *delayMilliseconds = 0;
        }
        if (! delayMilliseconds)
        {
            return E_POINTER;
        }
#if defined(ENABLE_TESTS)
        gScheduleQueryCount.fetch_add(1, std::memory_order_relaxed);
        if (! _hasTimeSample || _transitionActive || gTestTime.load(std::memory_order_acquire) != _sampledTestTime)
#else
        if (! _hasTimeSample || _transitionActive)
#endif
        {
            *delayMilliseconds = 1;
            return S_OK;
        }
        if (! std::isfinite(_millisecondsUntilSample) || _millisecondsUntilSample <= 1.0)
        {
            *delayMilliseconds = 1;
            return S_OK;
        }
        // Float frame deltas can leave an integral deadline just above a whole millisecond.
        const double remainingMilliseconds = std::round(_millisecondsUntilSample * 1'000.0) / 1'000.0;
        const double rounded               = std::ceil(remainingMilliseconds);
        *delayMilliseconds                 = static_cast<uint32_t>(std::clamp(rounded, 1.0, static_cast<double>(kRedXeMaximumScheduledFrameDelayMilliseconds)));
        return S_OK;
    }

private:
    void RefreshAtlasMetrics() noexcept
    {
        const uint32_t edge = _resources->AtlasEdgePixels();
        if (_atlasEdgePixels == edge)
            return;
        _atlasEdgePixels = edge;
        if (_hasTimeSample)
        {
            BuildDatePositions(_oldDate, _oldDatePositions);
            BuildDatePositions(_targetDate, _targetDatePositions);
        }
        ++_visualVersion;
    }

    void BuildDatePositions(const std::array<uint32_t, 12>& glyphs, std::array<float, 12>& positions) const noexcept
    {
        positions.fill(0.0f);
        const uint32_t count = std::min(glyphs[11], kDateGlyphCapacity);
        float totalAdvance   = 0.0f;
        for (uint32_t index = 0; index < count; ++index)
        {
            totalAdvance += glyphs[index] == kNoGlyph ? _resources->DateSpaceAdvance() : _resources->DateAdvance(glyphs[index]);
        }
        float pen = totalAdvance * -0.5f;
        for (uint32_t index = 0; index < count; ++index)
        {
            positions[index] = pen;
            pen += glyphs[index] == kNoGlyph ? _resources->DateSpaceAdvance() : _resources->DateAdvance(glyphs[index]);
        }
    }

    void SampleAndSnap(uint64_t testTime) noexcept
    {
        SYSTEMTIME sample{};
        ReadLocalClock(sample, testTime);
        _oldDigits    = DigitsForTime(sample);
        _targetDigits = _oldDigits;
        _oldDate      = GlyphsForDate(sample);
        _targetDate   = _oldDate;
        BuildDatePositions(_oldDate, _oldDatePositions);
        _targetDatePositions           = _oldDatePositions;
        _changedMask                   = 0;
        _dateChanged                   = false;
        _transitionActive              = false;
        _transitionElapsedMilliseconds = 0.0;
        _millisecondsUntilSample       = std::max(1.0, 1000.0 - static_cast<double>(sample.wMilliseconds));
        _hasTimeSample                 = true;
        _sampledTestTime               = testTime;
        ++_visualVersion;
    }

    void SampleAndTransition(uint64_t testTime) noexcept
    {
        SYSTEMTIME sample{};
        ReadLocalClock(sample, testTime);
        _millisecondsUntilSample = std::max(1.0, 1000.0 - static_cast<double>(sample.wMilliseconds));
        _sampledTestTime         = testTime;
        BeginTransition(sample);
    }

    void BeginTransition(const SYSTEMTIME& sample) noexcept
    {
        const auto digits = DigitsForTime(sample);
        const auto date   = GlyphsForDate(sample);
        if (digits == _targetDigits && date == _targetDate)
        {
            return;
        }

        _oldDigits        = _targetDigits;
        _oldDate          = _targetDate;
        _oldDatePositions = _targetDatePositions;
        _targetDigits     = digits;
        _targetDate       = date;
        BuildDatePositions(_targetDate, _targetDatePositions);
        _changedMask = 0;
        for (uint32_t index = 0; index < 6; ++index)
        {
            if (_oldDigits[index] != _targetDigits[index])
            {
                _changedMask |= 1U << index;
            }
        }
        _dateChanged                   = _oldDate != _targetDate;
        _transitionActive              = _changedMask != 0 || _dateChanged;
        _transitionElapsedMilliseconds = 0.0;
        ++_visualVersion;
    }

    void AdvanceTransition(double deltaMilliseconds) noexcept
    {
        if (! _transitionActive)
        {
            return;
        }
        _transitionElapsedMilliseconds += deltaMilliseconds;
        if (_transitionElapsedMilliseconds >= static_cast<double>(_configuration.flipDurationMilliseconds))
        {
            _transitionElapsedMilliseconds = static_cast<double>(_configuration.flipDurationMilliseconds);
            _oldDigits                     = _targetDigits;
            _oldDate                       = _targetDate;
            _oldDatePositions              = _targetDatePositions;
            _changedMask                   = 0;
            _dateChanged                   = false;
            _transitionActive              = false;
        }
        ++_visualVersion;
    }

    void UpdateLayout(const RedXeWidgetFrameContext& frame) noexcept
    {
        if (_layoutWidth == frame.widthPixels && _layoutHeight == frame.heightPixels && _layoutDpi == frame.dpi)
        {
            return;
        }
        _layoutWidth              = frame.widthPixels;
        _layoutHeight             = frame.heightPixels;
        _layoutDpi                = frame.dpi;
        const float width         = static_cast<float>(frame.widthPixels);
        const float height        = static_cast<float>(frame.heightPixels);
        _scale                    = std::min(width / 1450.0f, height / 600.0f);
        _cardWidth                = 195.0f * _scale;
        _cardHeight               = 310.0f * _scale;
        _pairGap                  = 10.0f * _scale;
        _groupGap                 = 65.0f * _scale;
        const float totalWidth    = 6.0f * _cardWidth + 3.0f * _pairGap + 2.0f * _groupGap;
        _originX                  = (width - totalWidth) * 0.5f;
        const float contentHeight = 430.0f * _scale;
        _originY                  = (height - contentHeight) * 0.5f;
        _dateY                    = _originY + _cardHeight + 54.0f * _scale;
        ++_visualVersion;
    }

    void BuildConstants(const RedXeWidgetFrameContext& frame, DeskClockConstants& constants) const noexcept
    {
        constants.targetSize[0] = static_cast<float>(frame.widthPixels);
        constants.targetSize[1] = static_cast<float>(frame.heightPixels);
        constants.targetSize[2] = static_cast<float>(frame.dpi);
        // Atlas coordinates are normalized, so the shader needs only the edge length of the live tier.
        constants.targetSize[3] = static_cast<float>(_atlasEdgePixels);
        constants.layout[0]     = _originX;
        constants.layout[1]     = _originY;
        constants.layout[2]     = _cardWidth;
        constants.layout[3]     = _cardHeight;
        constants.metrics[0]    = _pairGap;
        constants.metrics[1]    = _groupGap;
        constants.metrics[2]    = _dateY;
        constants.metrics[3]    = _scale;
        std::copy(_backgroundColor.begin(), _backgroundColor.end(), constants.backgroundColor);
        std::copy(_cardColor.begin(), _cardColor.end(), constants.cardColor);
        std::copy(_digitColor.begin(), _digitColor.end(), constants.digitColor);
        std::copy(_dateColor.begin(), _dateColor.end(), constants.dateColor);
        std::copy_n(_oldDigits.begin(), 4, constants.oldDigits0);
        std::copy_n(_oldDigits.begin() + 4, 4, constants.oldDigits1);
        std::copy_n(_targetDigits.begin(), 4, constants.targetDigits0);
        std::copy_n(_targetDigits.begin() + 4, 4, constants.targetDigits1);

        float overallProgress = 1.0f;
        uint32_t phase        = 0;
        float phaseProgress   = 1.0f;
        if (_transitionActive)
        {
            overallProgress = static_cast<float>(_transitionElapsedMilliseconds / static_cast<double>(_configuration.flipDurationMilliseconds));
            if (overallProgress < 0.5f)
            {
                phase         = 1;
                phaseProgress = SmootherStep(overallProgress * 2.0f);
            }
            else
            {
                phase         = 2;
                phaseProgress = SmootherStep((overallProgress - 0.5f) * 2.0f);
            }
        }
        constants.state[0]     = _changedMask;
        constants.state[1]     = phase;
        constants.state[2]     = _dateChanged ? 1U : 0U;
        constants.state[3]     = kDateGlyphCapacity;
        constants.animation[0] = phaseProgress;
        constants.animation[1] = SmootherStep(overallProgress);
        constants.animation[2] = _cardWidth > 0.0f ? std::min(0.08f, 12.0f * _scale / _cardWidth) : 0.02f;
        constants.animation[3] = _cardHeight > 0.0f ? std::max(0.002f, 2.0f * _scale / _cardHeight) : 0.004f;
        std::copy_n(_oldDate.begin(), 4, constants.oldDate0);
        std::copy_n(_oldDate.begin() + 4, 4, constants.oldDate1);
        std::copy_n(_oldDate.begin() + 8, 4, constants.oldDate2);
        std::copy_n(_targetDate.begin(), 4, constants.targetDate0);
        std::copy_n(_targetDate.begin() + 4, 4, constants.targetDate1);
        std::copy_n(_targetDate.begin() + 8, 4, constants.targetDate2);
        std::copy_n(_oldDatePositions.begin(), 4, constants.oldDatePositions0);
        std::copy_n(_oldDatePositions.begin() + 4, 4, constants.oldDatePositions1);
        std::copy_n(_oldDatePositions.begin() + 8, 4, constants.oldDatePositions2);
        std::copy_n(_targetDatePositions.begin(), 4, constants.targetDatePositions0);
        std::copy_n(_targetDatePositions.begin() + 4, 4, constants.targetDatePositions1);
        std::copy_n(_targetDatePositions.begin() + 8, 4, constants.targetDatePositions2);
    }

    wil::com_ptr_nothrow<IRedXeWidgetProvider> _providerOwner;
    DeskClockDeviceResources* _resources;
    DeskClockConfiguration _configuration;
    std::array<float, 4> _backgroundColor;
    std::array<float, 4> _cardColor;
    std::array<float, 4> _digitColor;
    std::array<float, 4> _dateColor;
    std::array<uint32_t, 8> _oldDigits{};
    std::array<uint32_t, 8> _targetDigits{};
    std::array<uint32_t, 12> _oldDate{};
    std::array<uint32_t, 12> _targetDate{};
    std::array<float, 12> _oldDatePositions{};
    std::array<float, 12> _targetDatePositions{};
    bool _deviceAttached                  = false;
    bool _hasTimeSample                   = false;
    bool _transitionActive                = false;
    bool _dateChanged                     = false;
    uint32_t _changedMask                 = 0;
    uint32_t _requestedAtlasScale         = 1;
    uint32_t _atlasEdgePixels             = 0;
    uint64_t _sampledTestTime             = 0;
    double _millisecondsUntilSample       = 1.0;
    double _transitionElapsedMilliseconds = 0.0;
    uint64_t _visualVersion               = 1;
    uint32_t _layoutWidth                 = 0;
    uint32_t _layoutHeight                = 0;
    uint32_t _layoutDpi                   = 0;
    float _scale                          = 1.0f;
    float _cardWidth                      = 210.0f;
    float _cardHeight                     = 360.0f;
    float _pairGap                        = 14.0f;
    float _groupGap                       = 70.0f;
    float _originX                        = 0.0f;
    float _originY                        = 0.0f;
    float _dateY                          = 0.0f;
};
#pragma warning(pop)

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
class DeskClockProvider final : public RedXeComObject<DeskClockProvider, IRedXeWidgetProvider>
{
public:
    explicit DeskClockProvider(const DeskClockConfiguration& configuration) noexcept : _configuration(configuration)
    {
#if defined(ENABLE_TESTS)
        gLiveProviderCount.fetch_add(1, std::memory_order_relaxed);
#endif
    }

    ~DeskClockProvider()
    {
#if defined(ENABLE_TESTS)
        gLiveProviderCount.fetch_sub(1, std::memory_order_relaxed);
#endif
    }

    HRESULT STDMETHODCALLTYPE GetWidgetTypes(const RedXeWidgetTypeDescriptor** descriptors, uint32_t* count) noexcept override
    {
        if (descriptors)
        {
            *descriptors = nullptr;
        }
        if (count)
        {
            *count = 0;
        }
        if (! descriptors || ! count)
        {
            return E_POINTER;
        }
        *descriptors = kWidgetTypes.data();
        *count       = static_cast<uint32_t>(kWidgetTypes.size());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CreateWidget(const char* typeId, const char* instanceId, IRedXeWidget** widget) noexcept override
    {
        if (! widget)
        {
            return E_POINTER;
        }
        *widget = nullptr;
        if (! typeId || ! RedXeIsValidMachineId(instanceId))
        {
            return E_INVALIDARG;
        }
        if (! RedXeAsciiEqualsIgnoreCase(typeId, kWidgetTypeId))
        {
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
        wil::com_ptr_nothrow<IRedXeWidgetProvider> providerOwner;
        HRESULT result = QueryInterface(__uuidof(IRedXeWidgetProvider), reinterpret_cast<void**>(providerOwner.put()));
        if (FAILED(result))
        {
            return result;
        }
        auto* created = new (std::nothrow) DeskClockWidget(std::move(providerOwner), _resources, _configuration);
        if (! created)
        {
            return E_OUTOFMEMORY;
        }
        *widget = static_cast<IRedXeWidget*>(created);
        return S_OK;
    }

private:
    DeskClockConfiguration _configuration;
    DeskClockDeviceResources _resources;
};
#pragma warning(pop)

// The whole glyph chain stays under 1.5 MiB of R8 coverage. Mip 0 is 1 MiB; the two filtered levels add 320 KiB.
static_assert(kGlyphAtlasBytes == 1024U * 1024U + 512U * 512U + 256U * 256U);
static_assert(kGlyphAtlasBytes < 3U * 512U * 1024U);
static_assert(sizeof(DeskClockDeviceResources) < 32U * 1024U);
static_assert(sizeof(DeskClockProvider) < 32U * 1024U);
static_assert(sizeof(DeskClockWidget) < 4U * 1024U);

HRESULT CreateDeskClockProvider(REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost*, void** result) noexcept
{
    if (interfaceId != __uuidof(IRedXeWidgetProvider))
    {
        return E_NOINTERFACE;
    }
    DeskClockConfiguration configuration{};
    const HRESULT createResult = ReadFactoryConfiguration(options, configuration);
    if (FAILED(createResult))
    {
        return createResult;
    }
    auto* provider = new (std::nothrow) DeskClockProvider(configuration);
    if (! provider)
    {
        return E_OUTOFMEMORY;
    }
    *result = provider;
    return S_OK;
}

constexpr std::array kFactoryEntries{
    RedXeFactoryEntry{&kMetadata[0], CreateDeskClockProvider},
};
} // namespace

extern "C" HRESULT __stdcall RedXeCreate(REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost* host, const char* pluginId, void** result) noexcept
{
    return RedXeCreateFromFactoryEntries(kFactoryEntries.data(), static_cast<uint32_t>(kFactoryEntries.size()), interfaceId, options, host, pluginId, result);
}

extern "C" HRESULT __stdcall RedXeEnumeratePlugins(const RedXePluginMetadata** metadata, uint32_t* count) noexcept
{
    return RedXeEnumerateFactoryMetadata(kMetadata.data(), static_cast<uint32_t>(kMetadata.size()), metadata, count);
}

extern "C" HRESULT __stdcall RedXeGetPluginSettingsContract(const char* pluginId, const RedXePluginSettingsContract** contract) noexcept
{
    return RedXeGetStaticPluginSettingsContract(kPluginId, pluginId, &kSettingsContract, contract);
}

extern "C" void __stdcall RedXePluginShutdown() noexcept
{
#if defined(ENABLE_TESTS)
    gTestTime.store(0, std::memory_order_release);
#endif
}

#if defined(ENABLE_TESTS)
extern "C" HRESULT __stdcall RedXeDeskClockSetTestTime(const DeskClockTestTime* time) noexcept
{
    if (! time)
    {
        gTestTime.store(0, std::memory_order_release);
        return S_OK;
    }
    if (time->sizeBytes != sizeof(DeskClockTestTime) || time->year < 1601 || time->year > 4095 || time->month < 1 || time->month > 12 || time->dayOfWeek > 6 ||
        time->day < 1 || time->day > 31 || time->hour > 23 || time->minute > 59 || time->second > 59 || time->milliseconds > 999)
    {
        return E_INVALIDARG;
    }
    gTestTime.store(PackTestTime(*time), std::memory_order_release);
    return S_OK;
}

extern "C" HRESULT __stdcall RedXeDeskClockGetTestDiagnostics(DeskClockTestDiagnostics* diagnostics) noexcept
{
    if (! diagnostics)
    {
        return E_POINTER;
    }
    if (diagnostics->sizeBytes != sizeof(DeskClockTestDiagnostics))
    {
        return E_INVALIDARG;
    }
    diagnostics->liveProviders          = gLiveProviderCount.load(std::memory_order_relaxed);
    diagnostics->liveWidgets            = gLiveWidgetCount.load(std::memory_order_relaxed);
    diagnostics->liveDeviceResourceSets = gLiveDeviceResourceSetCount.load(std::memory_order_relaxed);
    diagnostics->timeSamples            = gTimeSampleCount.load(std::memory_order_relaxed);
    diagnostics->constantUploads        = gConstantUploadCount.load(std::memory_order_relaxed);
    diagnostics->drawCalls              = gDrawCallCount.load(std::memory_order_relaxed);
    diagnostics->scheduleQueries        = gScheduleQueryCount.load(std::memory_order_relaxed);
    diagnostics->typographyBuilds       = gTypographyBuildCount.load(std::memory_order_relaxed);
    const uint32_t liveScale            = gLiveLargeAtlasCount.load(std::memory_order_relaxed) != 0 ? kGlyphAtlasMaxScale : 1U;
    diagnostics->atlasBytes             = GlyphAtlasBytesForScale(liveScale == 0 ? 1U : liveScale);
    diagnostics->atlasScale             = liveScale;
    diagnostics->atlasEdgePixels        = kGlyphAtlasSize * liveScale;
    diagnostics->targetSizeChanges      = gTargetSizeChangeCount.load(std::memory_order_relaxed);
    diagnostics->constantBytes          = sizeof(DeskClockConstants);
    return S_OK;
}
#endif
