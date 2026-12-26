#define REDXE_PLUGIN_EXPORTS
#include "PlugInterfaces/FactoryImpl.h"
#include "PlugInterfaces/Widget.h"

#include <array>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdint>
#include <new>
#include <utility>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#include <wil/resource.h>
#pragma warning(pop)

namespace
{
constexpr char kPluginId[]         = "builtin.gdi-orbit";
constexpr char kWidgetTypeId[]     = "gdi-orbit";
constexpr char kSettingsSchema[]   = R"json({"type":"object","additionalProperties":false})json";
constexpr char kSettingsDefaults[] = R"json({})json";
constexpr RedXePluginSettingsContract kSettingsContract{
    sizeof(RedXePluginSettingsContract),
    kSettingsSchema,
    sizeof(kSettingsSchema) - 1,
    kSettingsDefaults,
    sizeof(kSettingsDefaults) - 1,
};
constexpr wchar_t kWindowClassName[]          = L"RedXe.Plugin.GdiOrbit";
constexpr UINT_PTR kAnimationTimer            = 1;
constexpr UINT kAnimationIntervalMilliseconds = 33;
constexpr double kPi                          = 3.14159265358979323846;

HINSTANCE g_moduleInstance = nullptr;

constexpr std::array kMetadata{
    RedXePluginMetadata{
        sizeof(RedXePluginMetadata),
        kPluginId,
        L"GDI Orbit",
        L"Low-resource native-window demo with a double-buffered GDI animation.",
        L"RedXe",
        L"1.0.0",
        RedXePluginCapabilityWidgetProvider,
    },
};

constexpr std::array kWidgetTypes{
    RedXeWidgetTypeDescriptor{
        sizeof(RedXeWidgetTypeDescriptor),
        kWidgetTypeId,
        L"GDI Orbit",
        L"Animated Xenon orbit rendered by a plugin-owned GDI child window.",
        797.0f,
        308.0f,
        280.0f,
        180.0f,
        RedXeWidgetFlagNone,
    },
};

[[nodiscard]] int ScaleForDpi(int value, UINT dpi) noexcept
{
    return MulDiv(value, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

[[nodiscard]] HRESULT LastErrorOrFailure() noexcept
{
    const DWORD error = GetLastError();
    return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
}

[[nodiscard]] HRESULT EnsureWindowClass() noexcept;

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
class GdiOrbitWidget final : public RedXeComObject<GdiOrbitWidget, IRedXeWidget, IRedXeWindowWidget, IRedXeRaisedWidget>
{
public:
    GdiOrbitWidget(wil::com_ptr_nothrow<IRedXeWidgetProvider>&& providerOwner, COLORREF background) noexcept
        : _providerOwner(std::move(providerOwner)),
          _background(background)
    {
    }

    ~GdiOrbitWidget()
    {
        Detach();
    }

    HRESULT STDMETHODCALLTYPE Attach(const RedXeWindowWidgetAttachContext* context) noexcept override
    {
        if (! context)
        {
            return E_POINTER;
        }
        if (context->sizeBytes != sizeof(RedXeWindowWidgetAttachContext) || ! context->container || context->widthPixels == 0 || context->heightPixels == 0 ||
            context->dpi == 0 || context->widthPixels > INT_MAX || context->heightPixels > INT_MAX || ! IsWindow(context->container))
        {
            return E_INVALIDARG;
        }
        if (_window)
        {
            return E_UNEXPECTED;
        }

        DWORD processId      = 0;
        const DWORD threadId = GetWindowThreadProcessId(context->container, &processId);
        if (threadId == 0 || threadId != GetCurrentThreadId() || processId != GetCurrentProcessId())
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_THREAD_ID);
        }

        HRESULT result = EnsureWindowClass();
        if (FAILED(result))
        {
            return result;
        }

        _container        = context->container;
        const HWND window = CreateWindowExW(0,
                                            kWindowClassName,
                                            L"",
                                            WS_CHILD | WS_CLIPSIBLINGS,
                                            0,
                                            0,
                                            static_cast<int>(context->widthPixels),
                                            static_cast<int>(context->heightPixels),
                                            context->container,
                                            nullptr,
                                            g_moduleInstance,
                                            this);
        if (! window)
        {
            _container = nullptr;
            return HRESULT_FROM_WIN32(GetLastError());
        }

        result = RebuildDrawingResources(context->widthPixels, context->heightPixels, context->dpi);
        if (FAILED(result))
        {
            _window.reset();
            _container = nullptr;
            return result;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Resize(const RedXeWindowWidgetSizeContext* context) noexcept override
    {
        if (! context)
        {
            return E_POINTER;
        }
        if (context->sizeBytes != sizeof(RedXeWindowWidgetSizeContext) || context->widthPixels == 0 || context->heightPixels == 0 || context->dpi == 0 ||
            context->widthPixels > INT_MAX || context->heightPixels > INT_MAX)
        {
            return E_INVALIDARG;
        }
        if (! _window)
        {
            return E_UNEXPECTED;
        }

        if (! SetWindowPos(
                _window.get(), nullptr, 0, 0, static_cast<int>(context->widthPixels), static_cast<int>(context->heightPixels), SWP_NOACTIVATE | SWP_NOZORDER))
        {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        return RebuildDrawingResources(context->widthPixels, context->heightPixels, context->dpi);
    }

    HRESULT STDMETHODCALLTYPE GetRaisedExtent(RedXeRaisedExtent* extent) noexcept override
    {
        if (! extent)
        {
            return E_POINTER;
        }
        *extent = RedXeRaisedExtentQuarter;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetRaised(BOOL) noexcept override
    {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetVisible(BOOL visible) noexcept override
    {
        const bool shouldShow = visible != FALSE;
        if (_visible == shouldShow)
        {
            return S_OK;
        }
        if (! _window)
        {
            return E_UNEXPECTED;
        }

        if (shouldShow)
        {
            _resumeTick = GetTickCount64();
            if (SetTimer(_window.get(), kAnimationTimer, kAnimationIntervalMilliseconds, nullptr) == 0)
            {
                return LastErrorOrFailure();
            }
            _timerRunning = true;
            _visible      = true;
            ShowWindow(_window.get(), SW_SHOWNA);
            InvalidateRect(_window.get(), nullptr, FALSE);
        }
        else
        {
            if (_timerRunning)
            {
                KillTimer(_window.get(), kAnimationTimer);
                _timerRunning = false;
            }
            if (_visible)
            {
                _elapsedBeforePause += GetTickCount64() - _resumeTick;
            }
            _visible = false;
            ShowWindow(_window.get(), SW_HIDE);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CollectPersistentSettings(char* jsonUtf8, uint32_t capacityBytes, uint32_t* writtenBytes) noexcept override
    {
        return RedXeCollectNoPersistentSettings(jsonUtf8, capacityBytes, writtenBytes);
    }

    void STDMETHODCALLTYPE Detach() noexcept override
    {
        if (! _window)
        {
            return;
        }

        (void)SetVisible(FALSE);
        _window.reset();
    }

private:
    struct DrawingStyle final
    {
        wil::unique_hbrush background;
        wil::unique_hbrush panel;
        wil::unique_hbrush red;
        wil::unique_hbrush cyan;
        wil::unique_hbrush dim;
        wil::unique_hpen grid;
        wil::unique_hpen orbit;
        wil::unique_hpen accent;
        wil::unique_hfont title;
        wil::unique_hfont symbol;
        wil::unique_hfont detail;
    };

    static LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
    {
        auto* widget = reinterpret_cast<GdiOrbitWidget*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            widget             = static_cast<GdiOrbitWidget*>(create->lpCreateParams);
            widget->_window.reset(window);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(widget));
        }

        if (! widget)
        {
            return DefWindowProcW(window, message, wParam, lParam);
        }

        switch (message)
        {
            case WM_TIMER:
                if (wParam == kAnimationTimer && widget->_visible)
                {
                    InvalidateRect(window, nullptr, FALSE);
                    return 0;
                }
                break;
            case WM_ERASEBKGND: return 1;
            case WM_PAINT: widget->Paint(); return 0;
            case WM_NCDESTROY:
                if (widget->_window.get() == window)
                {
                    (void)widget->_window.release();
                }
                SetWindowLongPtrW(window, GWLP_USERDATA, 0);
                widget->ReleaseDrawingResources();
                widget->_container          = nullptr;
                widget->_visible            = false;
                widget->_timerRunning       = false;
                widget->_elapsedBeforePause = 0;
                widget->_resumeTick         = 0;
                return DefWindowProcW(window, message, wParam, lParam);
            default: break;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }

    [[nodiscard]] HRESULT RebuildDrawingResources(uint32_t width, uint32_t height, UINT dpi) noexcept
    {
        wil::unique_hdc newDc;
        auto dc = _memoryDc.get();
        if (! dc)
        {
            newDc.reset(CreateCompatibleDC(nullptr));
            dc = newDc.get();
            if (! dc)
            {
                return LastErrorOrFailure();
            }
        }

        wil::unique_hbitmap surface;
        if (! _surface || width != _width || height != _height)
        {
            BITMAPINFO information{};
            information.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            information.bmiHeader.biWidth       = static_cast<LONG>(width);
            information.bmiHeader.biHeight      = -static_cast<LONG>(height);
            information.bmiHeader.biPlanes      = 1;
            information.bmiHeader.biBitCount    = 32;
            information.bmiHeader.biCompression = BI_RGB;
            void* pixels                        = nullptr;
            surface.reset(CreateDIBSection(dc, &information, DIB_RGB_COLORS, &pixels, nullptr, 0));
            if (! surface || ! pixels)
            {
                return LastErrorOrFailure();
            }
        }

        DrawingStyle style;
        const bool replaceStyle = _dpi != dpi || ! _style.background;
        if (replaceStyle)
        {
            style.background.reset(CreateSolidBrush(_background));
            style.panel.reset(CreateSolidBrush(RGB(15, 18, 28)));
            style.red.reset(CreateSolidBrush(RGB(222, 42, 54)));
            style.cyan.reset(CreateSolidBrush(RGB(52, 202, 208)));
            style.dim.reset(CreateSolidBrush(RGB(78, 86, 105)));
            style.grid.reset(CreatePen(PS_SOLID, 1, RGB(21, 27, 40)));
            style.orbit.reset(CreatePen(PS_SOLID, ScaleForDpi(1, dpi), RGB(64, 71, 88)));
            style.accent.reset(CreatePen(PS_SOLID, ScaleForDpi(2, dpi), RGB(222, 42, 54)));
            style.title.reset(CreateFontW(-ScaleForDpi(13, dpi),
                                          0,
                                          0,
                                          0,
                                          FW_SEMIBOLD,
                                          FALSE,
                                          FALSE,
                                          FALSE,
                                          DEFAULT_CHARSET,
                                          OUT_DEFAULT_PRECIS,
                                          CLIP_DEFAULT_PRECIS,
                                          CLEARTYPE_QUALITY,
                                          DEFAULT_PITCH | FF_SWISS,
                                          L"Segoe UI"));
            style.symbol.reset(CreateFontW(-ScaleForDpi(44, dpi),
                                           0,
                                           0,
                                           0,
                                           FW_BOLD,
                                           FALSE,
                                           FALSE,
                                           FALSE,
                                           DEFAULT_CHARSET,
                                           OUT_DEFAULT_PRECIS,
                                           CLIP_DEFAULT_PRECIS,
                                           CLEARTYPE_QUALITY,
                                           DEFAULT_PITCH | FF_SWISS,
                                           L"Segoe UI"));
            style.detail.reset(CreateFontW(-ScaleForDpi(11, dpi),
                                           0,
                                           0,
                                           0,
                                           FW_NORMAL,
                                           FALSE,
                                           FALSE,
                                           FALSE,
                                           DEFAULT_CHARSET,
                                           OUT_DEFAULT_PRECIS,
                                           CLIP_DEFAULT_PRECIS,
                                           CLEARTYPE_QUALITY,
                                           DEFAULT_PITCH | FF_SWISS,
                                           L"Segoe UI"));
            if (! style.background || ! style.panel || ! style.red || ! style.cyan || ! style.dim || ! style.grid || ! style.orbit || ! style.accent ||
                ! style.title || ! style.symbol || ! style.detail)
            {
                return LastErrorOrFailure();
            }
        }

        if (surface)
        {
            const auto prior = SelectObject(dc, surface.get());
            if (! prior || prior == HGDI_ERROR)
                return LastErrorOrFailure();
            if (! _surface)
                _previousBitmap = prior;
            _surface = std::move(surface);
            _width   = width;
            _height  = height;
        }
        if (newDc)
            _memoryDc = std::move(newDc);
        if (replaceStyle)
        {
            _style = std::move(style);
            _dpi   = dpi;
        }
        return S_OK;
    }

    void ReleaseDrawingResources() noexcept
    {
        if (_memoryDc && _surface)
        {
            SelectObject(_memoryDc.get(), _previousBitmap);
        }
        _memoryDc.reset();
        _surface.reset();
        _style          = {};
        _previousBitmap = nullptr;
        _width          = 0;
        _height         = 0;
        _dpi            = 0;
    }

    void Paint() noexcept
    {
        PAINTSTRUCT paint{};
        auto target = wil::BeginPaint(_window.get(), &paint);
        if (! target || ! _memoryDc || ! _surface || ! _style.background)
        {
            return;
        }

        DrawScene(_memoryDc.get());
        BitBlt(target.get(), 0, 0, static_cast<int>(_width), static_cast<int>(_height), _memoryDc.get(), 0, 0, SRCCOPY);
    }

    void DrawScene(HDC dc) noexcept
    {
        const RECT bounds{0, 0, static_cast<LONG>(_width), static_cast<LONG>(_height)};
        FillRect(dc, &bounds, _style.background.get());
        SetBkMode(dc, TRANSPARENT);

        HGDIOBJ previousPen = SelectObject(dc, _style.grid.get());
        const int grid      = ScaleForDpi(28, _dpi);
        for (int x = grid; x < static_cast<int>(_width); x += grid)
        {
            MoveToEx(dc, x, 0, nullptr);
            LineTo(dc, x, static_cast<int>(_height));
        }
        for (int y = grid; y < static_cast<int>(_height); y += grid)
        {
            MoveToEx(dc, 0, y, nullptr);
            LineTo(dc, static_cast<int>(_width), y);
        }

        const int centerX          = static_cast<int>(_width / 2U);
        const int centerY          = static_cast<int>(_height / 2U);
        const int minimumDimension = _width < _height ? static_cast<int>(_width) : static_cast<int>(_height);
        const int orbitRadiusX     = minimumDimension * 3 / 7;
        const int orbitRadiusY     = minimumDimension / 4;

        SelectObject(dc, _style.orbit.get());
        SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        Ellipse(dc, centerX - orbitRadiusX, centerY - orbitRadiusY, centerX + orbitRadiusX, centerY + orbitRadiusY);
        Ellipse(dc, centerX - orbitRadiusY, centerY - orbitRadiusX, centerX + orbitRadiusY, centerY + orbitRadiusX);

        const ULONGLONG elapsedMilliseconds = _elapsedBeforePause + (_visible ? GetTickCount64() - _resumeTick : 0ULL);
        const double angle                  = static_cast<double>(elapsedMilliseconds) * 0.00115;
        HGDIOBJ previousBrush               = SelectObject(dc, _style.dim.get());
        SelectObject(dc, GetStockObject(NULL_PEN));
        for (int trail = 7; trail >= 1; --trail)
        {
            const double trailAngle = angle - static_cast<double>(trail) * 0.13;
            const int x             = centerX + static_cast<int>(std::cos(trailAngle) * static_cast<double>(orbitRadiusX));
            const int y             = centerY + static_cast<int>(std::sin(trailAngle) * static_cast<double>(orbitRadiusY));
            const int radius        = ScaleForDpi(2 + (8 - trail) / 2, _dpi);
            Ellipse(dc, x - radius, y - radius, x + radius, y + radius);
        }

        SelectObject(dc, _style.red.get());
        const int redX      = centerX + static_cast<int>(std::cos(angle) * static_cast<double>(orbitRadiusX));
        const int redY      = centerY + static_cast<int>(std::sin(angle) * static_cast<double>(orbitRadiusY));
        const int redRadius = ScaleForDpi(7, _dpi);
        Ellipse(dc, redX - redRadius, redY - redRadius, redX + redRadius, redY + redRadius);

        SelectObject(dc, _style.cyan.get());
        const double cyanAngle = -angle * 0.72 + kPi * 0.5;
        const int cyanX        = centerX + static_cast<int>(std::cos(cyanAngle) * static_cast<double>(orbitRadiusY));
        const int cyanY        = centerY + static_cast<int>(std::sin(cyanAngle) * static_cast<double>(orbitRadiusX));
        const int cyanRadius   = ScaleForDpi(5, _dpi);
        Ellipse(dc, cyanX - cyanRadius, cyanY - cyanRadius, cyanX + cyanRadius, cyanY + cyanRadius);

        const int cardWidth  = ScaleForDpi(112, _dpi);
        const int cardHeight = ScaleForDpi(128, _dpi);
        RECT card{centerX - cardWidth / 2, centerY - cardHeight / 2, centerX + cardWidth / 2, centerY + cardHeight / 2};
        SelectObject(dc, _style.panel.get());
        SelectObject(dc, _style.accent.get());
        RoundRect(dc, card.left, card.top, card.right, card.bottom, ScaleForDpi(10, _dpi), ScaleForDpi(10, _dpi));

        HGDIOBJ previousFont = SelectObject(dc, _style.detail.get());
        SetTextColor(dc, RGB(188, 194, 207));
        RECT numberBounds{card.left + ScaleForDpi(10, _dpi), card.top + ScaleForDpi(7, _dpi), card.right, card.bottom};
        DrawTextW(dc, L"54", -1, &numberBounds, DT_LEFT | DT_TOP | DT_SINGLELINE);

        SelectObject(dc, _style.symbol.get());
        SetTextColor(dc, RGB(232, 50, 61));
        RECT symbolBounds{card.left, card.top + ScaleForDpi(25, _dpi), card.right, card.bottom};
        DrawTextW(dc, L"Xe", -1, &symbolBounds, DT_CENTER | DT_TOP | DT_SINGLELINE);

        SelectObject(dc, _style.detail.get());
        SetTextColor(dc, RGB(219, 222, 230));
        RECT xenonBounds{card.left, card.bottom - ScaleForDpi(29, _dpi), card.right, card.bottom};
        DrawTextW(dc, L"XENON", -1, &xenonBounds, DT_CENTER | DT_TOP | DT_SINGLELINE);

        SelectObject(dc, _style.title.get());
        SetTextColor(dc, RGB(239, 241, 246));
        RECT titleBounds{ScaleForDpi(18, _dpi), ScaleForDpi(14, _dpi), static_cast<LONG>(_width), ScaleForDpi(42, _dpi)};
        DrawTextW(dc, L"NATIVE WINDOW / GDI", -1, &titleBounds, DT_LEFT | DT_TOP | DT_SINGLELINE);

        SelectObject(dc, _style.detail.get());
        SetTextColor(dc, RGB(114, 124, 145));
        RECT statusBounds{ScaleForDpi(18, _dpi),
                          static_cast<LONG>(_height) - ScaleForDpi(35, _dpi),
                          static_cast<LONG>(_width) - ScaleForDpi(18, _dpi),
                          static_cast<LONG>(_height)};
        DrawTextW(dc, L"DOUBLE BUFFERED  •  30 FPS  •  IDLE WHEN HIDDEN", -1, &statusBounds, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);

        SelectObject(dc, previousFont);
        SelectObject(dc, previousBrush);
        SelectObject(dc, previousPen);
    }

    wil::com_ptr_nothrow<IRedXeWidgetProvider> _providerOwner;
    // Host-resolved dashboard background (RedXeFactoryOptions::backgroundColor) as a COLORREF for the GDI fill.
    COLORREF _background = RGB(0, 0, 0);
    HWND _container      = nullptr;
    wil::unique_hwnd _window;
    wil::unique_hdc _memoryDc;
    wil::unique_hbitmap _surface;
    HGDIOBJ _previousBitmap = nullptr;
    DrawingStyle _style;
    uint32_t _width               = 0;
    uint32_t _height              = 0;
    UINT _dpi                     = 0;
    ULONGLONG _elapsedBeforePause = 0;
    ULONGLONG _resumeTick         = 0;
    bool _timerRunning            = false;
    bool _visible                 = false;

    friend HRESULT EnsureWindowClass() noexcept;
};
#pragma warning(pop)

[[nodiscard]] HRESULT EnsureWindowClass() noexcept
{
    if (! g_moduleInstance)
    {
        return E_UNEXPECTED;
    }

    WNDCLASSEXW windowClass{};
    windowClass.cbSize        = sizeof(windowClass);
    windowClass.lpfnWndProc   = GdiOrbitWidget::WindowProcedure;
    windowClass.hInstance     = g_moduleInstance;
    windowClass.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = kWindowClassName;
    if (RegisterClassExW(&windowClass))
    {
        return S_OK;
    }

    const DWORD error = GetLastError();
    return error == ERROR_CLASS_ALREADY_EXISTS ? S_OK : HRESULT_FROM_WIN32(error);
}

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class GdiOrbitProvider final : public RedXeComObject<GdiOrbitProvider, IRedXeWidgetProvider>
{
public:
    explicit GdiOrbitProvider(COLORREF background) noexcept : _background(background)
    {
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
        if (! typeId || ! instanceId || instanceId[0] == '\0')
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

        auto* created = new (std::nothrow) GdiOrbitWidget(std::move(providerOwner), _background);
        if (! created)
        {
            return E_OUTOFMEMORY;
        }
        *widget = static_cast<IRedXeWidget*>(created);
        return S_OK;
    }

private:
    COLORREF _background;
};
#pragma warning(pop)

HRESULT CreateGdiOrbitProvider(REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost*, void** result) noexcept
{
    if (interfaceId != __uuidof(IRedXeWidgetProvider))
    {
        return E_NOINTERFACE;
    }

    const HRESULT configurationResult = RedXeValidateEmptyNormalizedConfiguration(options);
    if (FAILED(configurationResult))
    {
        return configurationResult;
    }

    const uint32_t rgb = RedXeBackgroundRgb(options);
    auto* provider     = new (std::nothrow)
        GdiOrbitProvider(RGB(static_cast<BYTE>((rgb >> 16U) & 0xFFU), static_cast<BYTE>((rgb >> 8U) & 0xFFU), static_cast<BYTE>(rgb & 0xFFU)));
    if (! provider)
    {
        return E_OUTOFMEMORY;
    }
    *result = provider;
    return S_OK;
}

constexpr std::array kFactoryEntries{
    RedXeFactoryEntry{&kMetadata[0], CreateGdiOrbitProvider},
};
} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) noexcept
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_moduleInstance = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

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
