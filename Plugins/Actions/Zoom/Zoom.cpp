#define REDXE_PLUGIN_EXPORTS
#include "Actions/ActionTargets.h"
#include "PlugInterfaces/Action.h"
#include "PlugInterfaces/FactoryImpl.h"
#include "ZoomSettings.h"

#include <array>
#include <cstdint>
#include <new>
#include <string_view>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#pragma warning(pop)

#include <yyjson.h>

namespace
{
// A dedicated action DLL (Plugins_Actions.md): no settings, no service, created on the first zoom.* execution.
constexpr std::array kMetadata{
    RedXePluginMetadata{sizeof(RedXePluginMetadata),
                        Zoom::kPluginId,
                        L"Zoom",
                        L"Open Zoom web meetings and forward meeting shortcuts to the desktop client.",
                        L"RedXe",
                        L"1.0.0",
                        RedXePluginCapabilityActions},
};

constexpr std::array kZoomActions{
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor), RedXeActionFlagDeferred, "zoom.open", L"Open Zoom web", L"", RedXeActionTargetNone, 0, 0, nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred,
                          "zoom.join",
                          L"Open Zoom meeting",
                          L"<https://zoom.us/j/... or /wc/.../join meeting link>",
                          RedXeActionTargetMeeting,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagTargetOptional,
                          "zoom.focus",
                          L"Focus Zoom window",
                          L"[foreground, exe:<image.exe>, class:<class>, or title:<substring>] (default exe:Zoom.exe)",
                          RedXeActionTargetWindow,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.mute",
                          L"Mute / unmute Zoom audio",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+A@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.video",
                          L"Start / stop Zoom video",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+V@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.share",
                          L"Start / stop Zoom screen share",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+S@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.share.pause",
                          L"Pause / resume Zoom screen share",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+T@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.record",
                          L"Start / stop Zoom local recording",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+R@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.raiseHand",
                          L"Raise / lower Zoom hand",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+Y@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.chat",
                          L"Toggle Zoom chat",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+H@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.participants",
                          L"Toggle Zoom participants",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+U@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.view",
                          L"Switch Zoom gallery / speaker view",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+F1@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
    RedXeActionDescriptor{sizeof(RedXeActionDescriptor),
                          RedXeActionFlagDeferred | RedXeActionFlagInjectsInput | RedXeActionFlagTargetOptional | RedXeActionFlagWindowSuffix,
                          "zoom.leave",
                          L"Leave Zoom meeting",
                          L"[<chord|wait:ms>[,...][@<window>]] (default Alt+Q@exe:Zoom.exe)",
                          RedXeActionTargetChords,
                          0,
                          0,
                          nullptr},
};
struct ZoomForwardedAction final
{
    size_t descriptorIndex;
    std::string_view actionName;
    const char* hostAction;
    const char* defaultTarget;
};
constexpr std::array kZoomForwardedActions{
    ZoomForwardedAction{2, "zoom.focus", "system.window.focus", "exe:Zoom.exe"},
    ZoomForwardedAction{3, "zoom.mute", "keys.press", "Alt+A@exe:Zoom.exe"},
    ZoomForwardedAction{4, "zoom.video", "keys.press", "Alt+V@exe:Zoom.exe"},
    ZoomForwardedAction{5, "zoom.share", "keys.press", "Alt+S@exe:Zoom.exe"},
    ZoomForwardedAction{6, "zoom.share.pause", "keys.press", "Alt+T@exe:Zoom.exe"},
    ZoomForwardedAction{7, "zoom.record", "keys.press", "Alt+R@exe:Zoom.exe"},
    ZoomForwardedAction{8, "zoom.raiseHand", "keys.press", "Alt+Y@exe:Zoom.exe"},
    ZoomForwardedAction{9, "zoom.chat", "keys.press", "Alt+H@exe:Zoom.exe"},
    ZoomForwardedAction{10, "zoom.participants", "keys.press", "Alt+U@exe:Zoom.exe"},
    ZoomForwardedAction{11, "zoom.view", "keys.press", "Alt+F1@exe:Zoom.exe"},
    ZoomForwardedAction{12, "zoom.leave", "keys.press", "Alt+Q@exe:Zoom.exe"},
};
consteval bool VerifyForwardedActions() noexcept
{
    std::array<bool, kZoomActions.size()> used{};
    for (const auto& entry : kZoomForwardedActions)
    {
        if (entry.descriptorIndex < 2 || entry.descriptorIndex >= kZoomActions.size() || used[entry.descriptorIndex] ||
            entry.actionName != kZoomActions[entry.descriptorIndex].name)
            return false;
        used[entry.descriptorIndex] = true;
    }
    return kZoomActions.size() == kZoomForwardedActions.size() + 2U;
}
static_assert(VerifyForwardedActions());

constexpr std::array kZoomNamespaces{
    RedXeActionNamespace{sizeof(RedXeActionNamespace), static_cast<uint32_t>(kZoomActions.size()), Zoom::kActionNamespace, kZoomActions.data()}};
constexpr RedXeActionContract kZoomActionContract{sizeof(RedXeActionContract), static_cast<uint32_t>(kZoomNamespaces.size()), kZoomNamespaces.data()};

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class ZoomActions final : public RedXeComObject<ZoomActions, IRedXeActionPack>
{
public:
    explicit ZoomActions(IRedXeHost* host) noexcept : _host(host)
    {
    }

    // The host creates the executor with the empty {"plugin":{},"instance":{}} envelope; Zoom has no settings.
    [[nodiscard]] static HRESULT ParseConfiguration(const char* json, uint32_t bytes) noexcept
    {
        if (! json && bytes == 0)
        {
            return S_OK;
        }
        if (! json || bytes == 0)
        {
            return E_INVALIDARG;
        }
        yyjson_doc* document = yyjson_read(json, bytes, YYJSON_READ_NOFLAG);
        if (! document)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        yyjson_val* root     = yyjson_doc_get_root(document);
        yyjson_val* plugin   = yyjson_is_obj(root) ? yyjson_obj_get(root, "plugin") : nullptr;
        yyjson_val* instance = yyjson_is_obj(root) ? yyjson_obj_get(root, "instance") : nullptr;
        const bool valid     = yyjson_is_obj(root) && yyjson_obj_size(root) == 2 && yyjson_is_obj(plugin) && yyjson_obj_size(plugin) == 0 &&
                               yyjson_is_obj(instance) && yyjson_obj_size(instance) == 0;
        yyjson_doc_free(document);
        return valid ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    HRESULT STDMETHODCALLTYPE Execute(const RedXeActionRequest* request) noexcept override
    {
        if (! request || request->sizeBytes != sizeof(RedXeActionRequest) || ! request->actionUtf8)
        {
            return E_INVALIDARG;
        }
        const std::string_view action(request->actionUtf8);
        const char* hostAction = "system.launch";
        const char* hostTarget = nullptr;
        if (action == "zoom.open")
        {
            // A None target: an authored target is ignored (Action.h).
            hostTarget = Zoom::kWebJoinPage;
        }
        else if (action == "zoom.join" && request->targetUtf8 && RedXeActions::ParseMeeting(request->targetUtf8))
        {
            hostTarget = request->targetUtf8;
        }
        else
        {
            bool matched = false;
            for (const ZoomForwardedAction& entry : kZoomForwardedActions)
            {
                const RedXeActionDescriptor& descriptor = kZoomActions[entry.descriptorIndex];
                if (action == descriptor.name)
                {
                    if (request->targetUtf8 && request->targetUtf8[0] != '\0')
                    {
                        if (FAILED(RedXeActions::ValidateTarget(descriptor, request->targetUtf8)))
                        {
                            return E_INVALIDARG;
                        }
                        hostTarget = request->targetUtf8;
                    }
                    else
                    {
                        hostTarget = entry.defaultTarget;
                    }
                    hostAction = entry.hostAction;
                    matched    = true;
                    break;
                }
            }
            if (! matched)
            {
                return E_INVALIDARG;
            }
        }
        RedXeActionRequest forwarded{};
        forwarded.sizeBytes      = sizeof(forwarded);
        forwarded.actionUtf8     = hostAction;
        forwarded.targetUtf8     = hostTarget;
        forwarded.sourcePluginId = Zoom::kPluginId;
        // All Zoom actions are Deferred: the host drains the queued request after Execute returns.
        const HRESULT queued = _host->RequestAction(&forwarded);
        return FAILED(queued) ? queued : S_FALSE;
    }

private:
    // Borrowed from the process runtime, which releases this executor in PluginHost::Shutdown before it goes away.
    IRedXeHost* _host = nullptr;
};
#pragma warning(pop)

HRESULT CreateZoomActions(REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost* host, void** result) noexcept
{
    if (interfaceId != __uuidof(IRedXeActionPack))
    {
        return E_NOINTERFACE;
    }
    if (! host || ! result)
    {
        return E_POINTER;
    }
    if (options && (options->sizeBytes != sizeof(RedXeFactoryOptions) || options->configurationBytes > kRedXeMaximumFactoryConfigurationBytes))
    {
        return E_INVALIDARG;
    }
    const HRESULT parsed = ZoomActions::ParseConfiguration(options ? options->configurationJsonUtf8 : nullptr, options ? options->configurationBytes : 0);
    if (FAILED(parsed))
    {
        return parsed;
    }
    wil::com_ptr_nothrow<ZoomActions> actions;
    actions.attach(new (std::nothrow) ZoomActions(host));
    if (! actions)
    {
        return E_OUTOFMEMORY;
    }
    *result = static_cast<IRedXeActionPack*>(actions.detach());
    return S_OK;
}

constexpr std::array kFactoryEntries{RedXeFactoryEntry{&kMetadata[0], CreateZoomActions}};
} // namespace

extern "C" HRESULT __stdcall RedXeCreate(REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost* host, const char* pluginId, void** result) noexcept
{
    return RedXeCreateFromFactoryEntries(kFactoryEntries.data(), static_cast<uint32_t>(kFactoryEntries.size()), interfaceId, options, host, pluginId, result);
}

extern "C" HRESULT __stdcall RedXeEnumeratePlugins(const RedXePluginMetadata** metadata, uint32_t* count) noexcept
{
    return RedXeEnumerateFactoryMetadata(kMetadata.data(), static_cast<uint32_t>(kMetadata.size()), metadata, count);
}

extern "C" HRESULT __stdcall RedXeGetActionContract(const char* pluginId, const RedXeActionContract** contract) noexcept
{
    if (! contract)
    {
        return E_POINTER;
    }
    *contract = nullptr;
    if (! RedXeAsciiEqualsIgnoreCase(pluginId, Zoom::kPluginId))
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    *contract = &kZoomActionContract;
    return S_OK;
}
