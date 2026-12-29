#include "ohmymeme/input_context.h"

#include <UIAutomation.h>

#include <iostream>

namespace {

ohmymeme::InputControlMetadata metadata(
    ohmymeme::InputClientKind kind, int control_type,
    const wchar_t* class_name, const wchar_t* automation_id,
    bool text_pattern, bool value_pattern, ohmymeme::InputRect rect,
    ohmymeme::InputRect window_rect,
    std::vector<ohmymeme::InputAncestorMetadata> ancestors = {}) {
    return {kind, control_type, class_name, automation_id, text_pattern,
            value_pattern, rect, window_rect, std::move(ancestors)};
}

}  // namespace

int main() {
    using ohmymeme::InputClientKind;

    if (ohmymeme::classify_input_client(
            L"C:\\Program Files\\Tencent\\QQ\\QQ.exe") !=
            InputClientKind::qq ||
        ohmymeme::classify_input_client(
            L"C:\\Program Files\\Tencent\\Weixin\\Weixin.exe") !=
            InputClientKind::wechat ||
        ohmymeme::classify_input_client(
            L"C:\\Program Files\\Tencent\\WeChat\\WeChat.exe") !=
            InputClientKind::wechat ||
        ohmymeme::classify_input_client(
            L"C:\\Windows\\explorer.exe") != InputClientKind::unknown) {
        std::cerr << "input client classification failed\n";
        return 1;
    }
    if (ohmymeme::classify_input_window(0) != InputClientKind::unknown) {
        std::cerr << "invalid window was classified as a chat client\n";
        return 2;
    }

    ohmymeme::InputTarget unsupported;
    unsupported.kind = InputClientKind::qq;
    unsupported.process_id = 42;
    unsupported.window = 100;
    unsupported.supported = false;
    unsupported.reason = "unsupported_text_source";
    if (ohmymeme::input_target_ready(unsupported)) {
        std::cerr << "unsupported text source was accepted\n";
        return 3;
    }

    ohmymeme::InputTarget missing_window;
    missing_window.kind = InputClientKind::wechat;
    missing_window.process_id = 43;
    missing_window.supported = true;
    missing_window.text = L"你好";
    missing_window.edit_rect = {20, 30, 220, 130};
    if (ohmymeme::input_target_ready(missing_window)) {
        std::cerr << "missing target window was accepted\n";
        return 3;
    }

    ohmymeme::InputTarget invalid_rect;
    invalid_rect.kind = InputClientKind::qq;
    invalid_rect.process_id = 44;
    invalid_rect.window = 101;
    invalid_rect.supported = true;
    invalid_rect.text = L"好笑";
    invalid_rect.edit_rect = {20, 30, 20, 130};
    if (ohmymeme::input_target_ready(invalid_rect)) {
        std::cerr << "invalid input rectangle was accepted\n";
        return 4;
    }

    ohmymeme::InputTarget ready;
    ready.kind = InputClientKind::wechat;
    ready.process_id = 45;
    ready.window = 102;
    ready.element_key = "45:1.2.3";
    ready.supported = true;
    ready.text = L"太好笑了";
    ready.edit_rect = {20, 30, 220, 130};
    if (!ohmymeme::input_target_ready(ready)) {
        std::cerr << "valid input target was rejected\n";
        return 5;
    }

    const ohmymeme::InputRect window_rect{0, 0, 1000, 800};
    if (!ohmymeme::input_control_supported(metadata(
            InputClientKind::qq, UIA_GroupControlTypeId,
            L"ProseMirror ExEditor-qq-msg-editor is-empty", L"", true,
            false, {300, 580, 950, 760}, window_rect)) ||
        ohmymeme::input_control_supported(metadata(
            InputClientKind::qq, UIA_EditControlTypeId, L"", L"search", false,
            true, {20, 20, 260, 56}, window_rect)) ||
        !ohmymeme::input_control_supported(metadata(
            InputClientKind::qq, UIA_GroupControlTypeId,
            L"ProseMirror ExEditor-qq-msg-editor", L"", false, false,
            {300, 580, 950, 760}, window_rect))) {
        std::cerr << "QQNT ProseMirror queryable pattern classification failed\n";
        return 6;
    }

    const auto wechat_chat = metadata(
        InputClientKind::wechat, UIA_DocumentControlTypeId, L"", L"", false,
        false, {300, 570, 950, 750}, window_rect,
        {{UIA_PaneControlTypeId, L"Chrome_RenderWidgetHostHWND", L""},
         {UIA_GroupControlTypeId, L"conversation-panel", L"chat-panel"}});
    const auto wechat_search = metadata(
        InputClientKind::wechat, UIA_EditControlTypeId, L"TextInput",
        L"search", false, true, {20, 20, 280, 58}, window_rect,
        {{UIA_PaneControlTypeId, L"search-panel", L"global-search"}});
    const auto wechat_upper_document = metadata(
        InputClientKind::wechat, UIA_DocumentControlTypeId, L"", L"", true,
        false, {20, 20, 280, 60}, window_rect,
        {{UIA_PaneControlTypeId, L"Chrome_RenderWidgetHostHWND", L""}});
    const auto wechat_value_document = metadata(
        InputClientKind::wechat, UIA_DocumentControlTypeId, L"", L"", true,
        true, {300, 570, 950, 750}, window_rect,
        {{UIA_PaneControlTypeId, L"Chrome_RenderWidgetHostHWND", L""}});
    const auto wechat_real_chat = metadata(
        InputClientKind::wechat, UIA_EditControlTypeId,
        L"mmui::ChatInputField", L"chat_input_field", true, true,
        {1777, 1119, 2355, 1198}, window_rect,
        {{UIA_GroupControlTypeId, L"mmui::XHBoxView", L""},
         {UIA_GroupControlTypeId, L"mmui::XVBoxView", L""},
         {UIA_GroupControlTypeId, L"mmui::ChatInputView", L""},
         {UIA_GroupControlTypeId, L"mmui::XView", L""},
         {UIA_PaneControlTypeId, L"mmui::XSplitterView", L""},
         {UIA_GroupControlTypeId, L"mmui::ChatMessagePage",
          L"chat_message_page"}});
    if (!ohmymeme::input_control_supported(wechat_chat) ||
        !ohmymeme::input_control_supported(wechat_real_chat) ||
        ohmymeme::input_control_supported(wechat_search) ||
        ohmymeme::input_control_supported(wechat_upper_document) ||
        ohmymeme::input_control_supported(wechat_value_document) ||
        ohmymeme::input_control_rejection_reason(wechat_search) !=
            "wechat_search_editor" ||
        ohmymeme::input_control_rejection_reason(wechat_upper_document) !=
            "wechat_search_editor") {
        std::cerr << "WeChat conversation editor classification failed\n";
        return 7;
    }

    const auto diagnostic =
        ohmymeme::input_control_diagnostic_summary(wechat_search);
    if (diagnostic.find("type=") == std::string::npos ||
        diagnostic.find("automation_id=search") == std::string::npos ||
        diagnostic.find("text=") != std::string::npos ||
        diagnostic.find("name=") != std::string::npos ||
        diagnostic.find("value=") != std::string::npos) {
        std::cerr << "input diagnostic summary leaked content\n";
        return 8;
    }

    const auto stable_key_a = ohmymeme::stable_input_element_key(
        45, 102, wechat_chat);
    const auto stable_key_b = ohmymeme::stable_input_element_key(
        45, 102, wechat_chat);
    if (stable_key_a.empty() || stable_key_a != stable_key_b ||
        stable_key_a.find("1.2.3") != std::string::npos) {
        std::cerr << "stable input identity key is not stable\n";
        return 9;
    }

    const auto qq_empty = metadata(
        InputClientKind::qq, UIA_GroupControlTypeId,
        L"ProseMirror ExEditor-qq-msg-editor is-empty ProseMirror-focused",
        L"", true, false, {300, 580, 950, 760}, window_rect);
    const auto qq_typed = metadata(
        InputClientKind::qq, UIA_GroupControlTypeId,
        L"ProseMirror ExEditor-qq-msg-editor ProseMirror-focused", L"", true,
        false, {300, 580, 950, 760}, window_rect);
    if (ohmymeme::stable_input_element_key(45, 102, qq_empty) !=
        ohmymeme::stable_input_element_key(45, 102, qq_typed)) {
        std::cerr << "QQ dynamic editor class changed the identity key\n";
        return 10;
    }

    const auto qq_root = metadata(
        InputClientKind::qq, UIA_DocumentControlTypeId, L"",
        L"RootWebArea", true, true, {0, 0, 1000, 800}, window_rect);
    const auto qq_contact = metadata(
        InputClientKind::qq, UIA_GroupControlTypeId,
        L"item__content item-dragging-over", L"", false, false,
        {0, 0, 200, 80}, window_rect);
    if (!ohmymeme::qq_descendant_editor_fallback_allowed(qq_root) ||
        ohmymeme::qq_descendant_editor_fallback_allowed(qq_contact) ||
        ohmymeme::qq_descendant_editor_fallback_allowed(qq_empty)) {
        std::cerr << "QQ descendant fallback scope is not fail closed\n";
        return 11;
    }

    return 0;
}
