#include "ohmymeme/input_context.h"

#include "ohmymeme/diagnostic_log.h"

#include <UIAutomation.h>
#include <windows.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <sstream>

namespace ohmymeme {
namespace {

using Microsoft::WRL::ComPtr;

class TextChangedHandler final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          IUIAutomationEventHandler> {
public:
    explicit TextChangedHandler(std::function<void()> callback)
        : callback_(std::move(callback)) {}

    IFACEMETHODIMP HandleAutomationEvent(IUIAutomationElement*,
                                         EVENTID event_id) override {
        if (event_id == UIA_Text_TextChangedEventId && callback_) callback_();
        return S_OK;
    }

private:
    std::function<void()> callback_;
};

std::wstring element_string_property(IUIAutomationElement* element,
                                     PROPERTYID property) {
    if (element == nullptr) return {};
    VARIANT raw;
    VariantInit(&raw);
    std::wstring result;
    if (SUCCEEDED(element->GetCurrentPropertyValue(property, &raw)) &&
        raw.vt == VT_BSTR && raw.bstrVal != nullptr) {
        result.assign(raw.bstrVal, SysStringLen(raw.bstrVal));
    }
    VariantClear(&raw);
    return result;
}

bool element_bool_property(IUIAutomationElement* element,
                           PROPERTYID property) {
    if (element == nullptr) return false;
    VARIANT raw;
    VariantInit(&raw);
    const bool result =
        SUCCEEDED(element->GetCurrentPropertyValue(property, &raw)) &&
        raw.vt == VT_BOOL && raw.boolVal == VARIANT_TRUE;
    VariantClear(&raw);
    return result;
}

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0,
        nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

std::wstring lowercase(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), towlower);
    return value;
}

bool search_marker(const std::wstring& value) {
    const auto lowered = lowercase(value);
    return lowered.find(L"search") != std::wstring::npos ||
           lowered.find(L"find") != std::wstring::npos ||
           lowered.find(L"query") != std::wstring::npos;
}

bool contains_search_marker(const InputControlMetadata& metadata) {
    if (search_marker(metadata.class_name) ||
        search_marker(metadata.automation_id)) {
        return true;
    }
    return std::any_of(metadata.ancestors.begin(), metadata.ancestors.end(),
                       [](const auto& ancestor) {
                           return search_marker(ancestor.class_name) ||
                                  search_marker(ancestor.automation_id);
                       });
}

bool valid_rect(const InputRect& rect) {
    return rect.right > rect.left && rect.bottom > rect.top;
}

bool wechat_conversation_geometry(const InputControlMetadata& metadata) {
    if (!valid_rect(metadata.rect) || !valid_rect(metadata.window_rect)) {
        return false;
    }
    const auto width = metadata.rect.right - metadata.rect.left;
    const auto height = metadata.rect.bottom - metadata.rect.top;
    const auto window_height =
        metadata.window_rect.bottom - metadata.window_rect.top;
    const auto conversation_floor =
        metadata.window_rect.top + window_height / 3;
    return width >= 240 && height >= 48 &&
           metadata.rect.top >= conversation_floor;
}

bool wechat_chat_input_field(const InputControlMetadata& metadata) {
    if (metadata.kind != InputClientKind::wechat ||
        metadata.control_type != UIA_EditControlTypeId ||
        metadata.class_name.find(L"mmui::ChatInputField") ==
            std::wstring::npos ||
        metadata.automation_id != L"chat_input_field" ||
        contains_search_marker(metadata) ||
        !wechat_conversation_geometry(metadata)) {
        return false;
    }
    bool has_input_view = false;
    bool has_message_page = false;
    for (const auto& ancestor : metadata.ancestors) {
        has_input_view = has_input_view ||
                         ancestor.class_name.find(L"mmui::ChatInputView") !=
                             std::wstring::npos;
        has_message_page = has_message_page ||
                           ancestor.class_name.find(L"mmui::ChatMessagePage") !=
                               std::wstring::npos;
    }
    return has_input_view && has_message_page;
}

std::vector<InputAncestorMetadata> element_ancestors(
    IUIAutomation* automation, IUIAutomationElement* element) {
    std::vector<InputAncestorMetadata> result;
    if (automation == nullptr || element == nullptr) return result;
    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(automation->get_ControlViewWalker(&walker)) ||
        walker == nullptr) {
        return result;
    }
    ComPtr<IUIAutomationElement> current = element;
    for (int depth = 0; depth < 6; ++depth) {
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(current.Get(), &parent)) ||
            parent == nullptr) {
            break;
        }
        InputAncestorMetadata ancestor;
        parent->get_CurrentControlType(&ancestor.control_type);
        ancestor.class_name = element_string_property(
            parent.Get(), UIA_ClassNamePropertyId);
        ancestor.automation_id = element_string_property(
            parent.Get(), UIA_AutomationIdPropertyId);
        result.push_back(std::move(ancestor));
        current = std::move(parent);
    }
    return result;
}

InputControlMetadata element_metadata(IUIAutomation* automation,
                                      IUIAutomationElement* element,
                                      InputClientKind kind,
                                      const RECT& window_rect) {
    InputControlMetadata metadata;
    metadata.kind = kind;
    if (element == nullptr) return metadata;
    element->get_CurrentControlType(&metadata.control_type);
    metadata.class_name =
        element_string_property(element, UIA_ClassNamePropertyId);
    metadata.automation_id =
        element_string_property(element, UIA_AutomationIdPropertyId);
    metadata.text_pattern_available = element_bool_property(
        element, UIA_IsTextPatternAvailablePropertyId);
    metadata.value_pattern_available = element_bool_property(
        element, UIA_IsValuePatternAvailablePropertyId);
    RECT rect{};
    if (SUCCEEDED(element->get_CurrentBoundingRectangle(&rect))) {
        metadata.rect = {rect.left, rect.top, rect.right, rect.bottom};
    }
    metadata.window_rect = {window_rect.left, window_rect.top,
                            window_rect.right, window_rect.bottom};
    metadata.ancestors = element_ancestors(automation, element);
    return metadata;
}

void log_rejected_control_once(DWORD process_id, const std::string& key,
                               const InputControlMetadata& metadata,
                               const std::string& reason) {
    static std::mutex mutex;
    static std::string previous;
    const auto identity = std::to_string(process_id) + ':' + key + ':' +
                          input_control_diagnostic_summary(metadata) + ':' +
                          reason;
    std::scoped_lock lock(mutex);
    if (identity == previous) return;
    previous = identity;
    write_diagnostic_log("suggestion_input",
                         "rejected reason=" + reason + " " +
                             input_control_diagnostic_summary(metadata));
}

std::string runtime_key(IUIAutomationElement* element) {
    SAFEARRAY* raw = nullptr;
    if (element == nullptr ||
        FAILED(element->GetRuntimeId(&raw)) || raw == nullptr) {
        return {};
    }
    LONG lower = 0;
    LONG upper = -1;
    SafeArrayGetLBound(raw, 1, &lower);
    SafeArrayGetUBound(raw, 1, &upper);
    std::ostringstream output;
    for (LONG index = lower; index <= upper; ++index) {
        int value = 0;
        if (SUCCEEDED(SafeArrayGetElement(raw, &index, &value))) {
            if (index != lower) output << '.';
            output << value;
        }
    }
    SafeArrayDestroy(raw);
    return output.str();
}

ComPtr<IUIAutomationElement> find_qq_chat_editor(
    IUIAutomation* automation, HWND window) {
    if (automation == nullptr || window == nullptr) return nullptr;
    ComPtr<IUIAutomationElement> root;
    if (FAILED(automation->ElementFromHandle(window, &root)) ||
        root == nullptr) {
        return nullptr;
    }
    VARIANT expected;
    VariantInit(&expected);
    expected.vt = VT_I4;
    expected.lVal = UIA_GroupControlTypeId;
    ComPtr<IUIAutomationCondition> condition;
    if (FAILED(automation->CreatePropertyCondition(
            UIA_ControlTypePropertyId, expected, &condition)) ||
        condition == nullptr) {
        VariantClear(&expected);
        return nullptr;
    }
    VariantClear(&expected);
    ComPtr<IUIAutomationElementArray> matches;
    if (FAILED(root->FindAll(TreeScope_Descendants, condition.Get(),
                             &matches)) ||
        matches == nullptr) {
        return nullptr;
    }
    int length = 0;
    matches->get_Length(&length);
    for (int index = 0; index < length; ++index) {
        ComPtr<IUIAutomationElement> candidate;
        if (FAILED(matches->GetElement(index, &candidate)) ||
            candidate == nullptr) {
            continue;
        }
        const auto class_name =
            element_string_property(candidate.Get(), UIA_ClassNamePropertyId);
        if (class_name.find(L"ExEditor-qq-msg-editor") ==
            std::wstring::npos) {
            continue;
        }
        return candidate;
    }
    return nullptr;
}

std::wstring process_path(DWORD process_id) {
    const auto handle =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (handle == nullptr) return {};
    std::wstring result(32768, L'\0');
    DWORD length = static_cast<DWORD>(result.size());
    const bool ok = QueryFullProcessImageNameW(
                        handle, 0, result.data(), &length) != FALSE;
    CloseHandle(handle);
    if (!ok) return {};
    result.resize(length);
    return result;
}

bool read_element_text(IUIAutomationElement* element, std::wstring& text) {
    ComPtr<IUIAutomationValuePattern> value;
    if (SUCCEEDED(element->GetCurrentPattern(
                      UIA_ValuePatternId, &value)) &&
        value != nullptr) {
        BSTR raw = nullptr;
        if (SUCCEEDED(value->get_CurrentValue(&raw)) && raw != nullptr) {
            text.assign(raw, SysStringLen(raw));
            SysFreeString(raw);
            return true;
        }
    }
    ComPtr<IUIAutomationTextPattern> pattern;
    if (FAILED(element->GetCurrentPattern(
                   UIA_TextPatternId, &pattern)) ||
        pattern == nullptr) {
        return false;
    }
    ComPtr<IUIAutomationTextRange> range;
    if (FAILED(pattern->get_DocumentRange(&range)) || range == nullptr) {
        return false;
    }
    BSTR raw = nullptr;
    if (FAILED(range->GetText(4096, &raw)) || raw == nullptr) {
        return false;
    }
    text.assign(raw, SysStringLen(raw));
    SysFreeString(raw);
    return true;
}

}  // namespace

struct InputTextEventSubscription::Impl {
    ComPtr<IUIAutomation> automation;
    ComPtr<IUIAutomationElement> element;
    ComPtr<IUIAutomationEventHandler> handler;
};

InputClientKind classify_input_client(const wchar_t* executable_path) {
    if (executable_path == nullptr || *executable_path == L'\0') {
        return InputClientKind::unknown;
    }
    const auto name =
        std::filesystem::path(executable_path).filename().wstring();
    if (_wcsicmp(name.c_str(), L"QQ.exe") == 0) {
        return InputClientKind::qq;
    }
    if (_wcsicmp(name.c_str(), L"Weixin.exe") == 0 ||
        _wcsicmp(name.c_str(), L"WeChat.exe") == 0) {
        return InputClientKind::wechat;
    }
    return InputClientKind::unknown;
}

InputClientKind classify_input_window(std::uintptr_t window) {
    if (window == 0 || !IsWindow(reinterpret_cast<HWND>(window))) {
        return InputClientKind::unknown;
    }
    DWORD process_id = 0;
    GetWindowThreadProcessId(reinterpret_cast<HWND>(window), &process_id);
    if (process_id == 0) return InputClientKind::unknown;
    return classify_input_client(process_path(process_id).c_str());
}

bool input_control_supported(const InputControlMetadata& metadata) {
    if (metadata.kind == InputClientKind::qq) {
        return metadata.control_type == UIA_GroupControlTypeId &&
               metadata.class_name.find(L"ExEditor-qq-msg-editor") !=
                   std::wstring::npos;
    }
    if (wechat_chat_input_field(metadata)) {
        return true;
    }
    if (metadata.kind != InputClientKind::wechat ||
        metadata.control_type != UIA_DocumentControlTypeId ||
        metadata.value_pattern_available || contains_search_marker(metadata) ||
        !wechat_conversation_geometry(metadata)) {
        return false;
    }
    return std::any_of(metadata.ancestors.begin(), metadata.ancestors.end(),
                       [](const auto& ancestor) {
                           return ancestor.control_type ==
                                      UIA_PaneControlTypeId ||
                                  ancestor.control_type ==
                                      UIA_GroupControlTypeId;
                       });
}

std::string input_control_rejection_reason(
    const InputControlMetadata& metadata) {
    if (input_control_supported(metadata)) return "ok";
    if (metadata.kind == InputClientKind::qq) {
        return "qq_non_chat_editor";
    }
    if (metadata.kind == InputClientKind::wechat) {
        if (contains_search_marker(metadata) ||
            (valid_rect(metadata.rect) && valid_rect(metadata.window_rect) &&
             !wechat_conversation_geometry(metadata))) {
            return "wechat_search_editor";
        }
        return "wechat_unknown_editor";
    }
    return "unsupported_foreground_process";
}

std::string input_control_diagnostic_summary(
    const InputControlMetadata& metadata) {
    std::ostringstream output;
    output << "client=" << static_cast<int>(metadata.kind)
           << " type=" << metadata.control_type
           << " class=" << utf8(metadata.class_name)
           << " automation_id=" << utf8(metadata.automation_id)
           << " text_pattern=" << (metadata.text_pattern_available ? 1 : 0)
           << " value_pattern=" << (metadata.value_pattern_available ? 1 : 0)
           << " rect=" << metadata.rect.left << ',' << metadata.rect.top
           << ',' << metadata.rect.right << ',' << metadata.rect.bottom
           << " ancestors=";
    for (std::size_t index = 0; index < metadata.ancestors.size(); ++index) {
        if (index != 0) output << '|';
        const auto& ancestor = metadata.ancestors[index];
        output << ancestor.control_type << ':' << utf8(ancestor.class_name)
               << ':' << utf8(ancestor.automation_id);
    }
    return output.str();
}

std::string stable_input_element_key(std::uint32_t process_id,
                                     std::uintptr_t window,
                                     const InputControlMetadata& metadata) {
    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&](std::uint64_t value) {
        for (int index = 0; index < 8; ++index) {
            hash ^= (value >> (index * 8)) & 0xffULL;
            hash *= 1099511628211ULL;
        }
    };
    const auto mix_text = [&](const std::wstring& value) {
        mix(value.size());
        for (const auto character : value) {
            mix(static_cast<std::uint64_t>(character));
        }
    };
    mix(process_id);
    mix(static_cast<std::uint64_t>(window));
    mix(static_cast<std::uint64_t>(metadata.kind));
    mix(static_cast<std::uint64_t>(metadata.control_type));
    if (metadata.kind == InputClientKind::qq) {
        // QQNT toggles transient classes such as is-empty while editing.
        // The ExEditor marker is the stable identity approved by the filter.
        mix_text(L"ExEditor-qq-msg-editor");
    } else {
        mix_text(metadata.class_name);
    }
    mix_text(metadata.automation_id);
    for (const auto& ancestor : metadata.ancestors) {
        mix(static_cast<std::uint64_t>(ancestor.control_type));
        if (metadata.kind != InputClientKind::qq) {
            mix_text(ancestor.class_name);
        }
        mix_text(ancestor.automation_id);
    }
    std::ostringstream output;
    output << process_id << ':' << window << ':' << std::hex << hash;
    return output.str();
}

bool qq_descendant_editor_fallback_allowed(
    const InputControlMetadata& metadata) {
    return metadata.kind == InputClientKind::qq &&
           metadata.control_type == UIA_DocumentControlTypeId &&
           metadata.automation_id == L"RootWebArea" &&
           metadata.text_pattern_available &&
           metadata.value_pattern_available;
}

bool input_target_ready(const InputTarget& target) {
    return target.kind != InputClientKind::unknown &&
           target.process_id != 0 && target.window != 0 &&
           !target.element_key.empty() && target.supported &&
           target.edit_rect.right > target.edit_rect.left &&
           target.edit_rect.bottom > target.edit_rect.top;
}

InputTarget inspect_foreground_input() {
    InputTarget result;
    const auto window = GetForegroundWindow();
    if (window == nullptr) {
        result.reason = "foreground_window_missing";
        return result;
    }
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    result.kind = classify_input_client(process_path(process_id).c_str());
    result.process_id = process_id;
    result.window = reinterpret_cast<std::uintptr_t>(window);
    if (result.kind == InputClientKind::unknown) {
        result.reason = "unsupported_foreground_process";
        return result;
    }
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool owns_com = init == S_OK || init == S_FALSE;
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) {
        result.reason = "com_initialization_failed";
        return result;
    }
    ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&automation))) ||
        automation == nullptr) {
        if (owns_com) CoUninitialize();
        result.reason = "ui_automation_unavailable";
        return result;
    }
    ComPtr<IUIAutomationElement> focused;
    if (FAILED(automation->GetFocusedElement(&focused)) || focused == nullptr) {
        if (owns_com) CoUninitialize();
        result.reason = "focused_element_unavailable";
        return result;
    }
    int focused_pid = 0;
    focused->get_CurrentProcessId(&focused_pid);
    if (focused_pid != static_cast<int>(process_id)) {
        if (owns_com) CoUninitialize();
        result.reason = "focused_element_is_not_target_process";
        return result;
    }
    RECT window_rect{};
    GetWindowRect(window, &window_rect);
    auto metadata = element_metadata(automation.Get(), focused.Get(),
                                      result.kind, window_rect);
    if (qq_descendant_editor_fallback_allowed(metadata)) {
        if (auto candidate =
                find_qq_chat_editor(automation.Get(), window);
            candidate != nullptr) {
            focused = std::move(candidate);
            metadata = element_metadata(automation.Get(), focused.Get(),
                                         result.kind, window_rect);
            write_diagnostic_log("suggestion_input",
                                 "qq_editor_recovered_from_root");
        }
    }
    const auto key = runtime_key(focused.Get());
    if (!input_control_supported(metadata)) {
        if (owns_com) CoUninitialize();
        result.reason = input_control_rejection_reason(metadata);
        log_rejected_control_once(process_id, key, metadata, result.reason);
        return result;
    }
    if (!valid_rect(metadata.rect)) {
        if (owns_com) CoUninitialize();
        result.reason = "input_rectangle_unavailable";
        return result;
    }
    result.edit_rect = metadata.rect;
    UIA_HWND native_handle = 0;
    focused->get_CurrentNativeWindowHandle(&native_handle);
    result.edit_control = reinterpret_cast<std::uintptr_t>(native_handle);
    result.element_key = stable_input_element_key(process_id, result.window,
                                                  metadata);
    result.supported = read_element_text(focused.Get(), result.text);
    result.reason = result.supported ? "ok" : "unsupported_text_source";
    if (result.supported) {
        static std::mutex accepted_mutex;
        static std::string previous_accepted;
        static std::size_t previous_text_length = 0;
        const auto identity = std::to_string(process_id) + ":" +
                              result.element_key;
        std::scoped_lock lock(accepted_mutex);
        if (identity != previous_accepted ||
            result.text.size() != previous_text_length) {
            previous_accepted = identity;
            previous_text_length = result.text.size();
            write_diagnostic_log(
                "suggestion_input",
                "accepted text_length=" + std::to_string(result.text.size()) +
                    " " + input_control_diagnostic_summary(metadata));
        }
    } else {
        write_diagnostic_log("suggestion_input", "text_read_failed");
    }
    if (owns_com) CoUninitialize();
    return result;
}

InputTextEventSubscription::InputTextEventSubscription()
    : impl_(std::make_unique<Impl>()) {}

InputTextEventSubscription::~InputTextEventSubscription() { clear(); }

bool InputTextEventSubscription::subscribe_current(
    const std::function<void()>& callback) {
    clear();
    if (!callback) return false;
    const auto window = GetForegroundWindow();
    if (window == nullptr) return false;
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    const auto kind = classify_input_client(process_path(process_id).c_str());
    if (kind == InputClientKind::unknown) return false;

    ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&automation))) ||
        automation == nullptr) {
        return false;
    }
    ComPtr<IUIAutomationElement> element;
    if (FAILED(automation->GetFocusedElement(&element)) || element == nullptr) {
        return false;
    }
    int focused_pid = 0;
    element->get_CurrentProcessId(&focused_pid);
    if (focused_pid != static_cast<int>(process_id)) return false;
    RECT window_rect{};
    GetWindowRect(window, &window_rect);
    auto metadata =
        element_metadata(automation.Get(), element.Get(), kind, window_rect);
    if (qq_descendant_editor_fallback_allowed(metadata)) {
        if (auto candidate = find_qq_chat_editor(automation.Get(), window);
            candidate != nullptr) {
            element = std::move(candidate);
            metadata = element_metadata(automation.Get(), element.Get(), kind,
                                        window_rect);
        }
    }
    if (!input_control_supported(metadata) || !valid_rect(metadata.rect)) {
        return false;
    }
    auto handler = Microsoft::WRL::Make<TextChangedHandler>(callback);
    if (handler == nullptr ||
        FAILED(automation->AddAutomationEventHandler(
            UIA_Text_TextChangedEventId, element.Get(), TreeScope_Element,
            nullptr, handler.Get()))) {
        return false;
    }
    impl_->automation = std::move(automation);
    impl_->element = std::move(element);
    impl_->handler = std::move(handler);
    return true;
}

void InputTextEventSubscription::clear() {
    if (!impl_) return;
    if (impl_->automation && impl_->element && impl_->handler) {
        impl_->automation->RemoveAutomationEventHandler(
            UIA_Text_TextChangedEventId, impl_->element.Get(),
            impl_->handler.Get());
    }
    impl_->handler.Reset();
    impl_->element.Reset();
    impl_->automation.Reset();
}

bool InputTextEventSubscription::active() const {
    return impl_ && impl_->automation && impl_->element && impl_->handler;
}

}  // namespace ohmymeme
