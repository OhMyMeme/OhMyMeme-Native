const fs = require('fs');
const path = require('path');

const html = fs.readFileSync(
  path.join(__dirname, '..', 'resources', 'webui', 'settings.html'),
  'utf8',
);
const main = fs.readFileSync(
  path.join(__dirname, '..', 'src', 'main.cpp'),
  'utf8',
);
const index = fs.readFileSync(
  path.join(__dirname, '..', 'resources', 'webui', 'index.html'),
  'utf8',
);

if (!/Promise\.all\(\[\s*loadWeChatSyncAccounts/.test(html)) {
  throw new Error('settings initialization does not parallelize source probes');
}
if (/loadQQNTSyncAccounts|s-qqnt-sync-accounts/.test(html)) {
  throw new Error('removed QQ synchronization account probe is still present');
}
if (/<label class="check-row">\s*<label class="check-row">/.test(html) ||
    /<label>同步账号<\/label>[\s\S]*?<div[^>]*>QQ 账号<\/div>/.test(html)) {
  throw new Error('WeChat synchronization layout still contains removed QQ markup');
}
if (!/Promise\.all\(accounts\.map/.test(html)) {
  throw new Error('WeChat account probes are still serialized');
}
if (!/setTimeout\(\(\) => \{[\s\S]*loadWeChatSyncAccounts/.test(html)) {
  throw new Error('heavy source probes are not deferred after settings paint');
}
if (!/std::set<std::string>\{[\s\S]*"check_connectivity"/.test(main)) {
  throw new Error('connectivity probe is not dispatched off the WebView thread');
}
if (!/std::set<std::string>\{[\s\S]*"get_remote_orphans"/.test(main)) {
  throw new Error('remote orphan cleanup is not dispatched off the WebView thread');
}
for (const [name, source] of [['main', index], ['settings', html]]) {
  if (!/id="sync-progress-cancel-btn"/.test(source) ||
      !/api\('cancel_sync'\)/.test(source) ||
      !/r\s*&&\s*r\.cancelled/.test(source)) {
    throw new Error(`${name} sync progress does not provide normal cancellation`);
  }
}
if (!/let _orphanBusy = false/.test(html) ||
    !/function setOrphanBusy/.test(html) ||
    !/finally\s*\{\s*setOrphanBusy\(false\)/.test(html)) {
  throw new Error('remote orphan actions allow duplicate work while active');
}
if (!/id="s-system-notifications"/.test(html) ||
    !/system_notifications_enabled/.test(html)) {
  throw new Error('system notification setting is missing from Settings');
}
if (!/if \(imported > 0 \|\| duplicates > 0\) \{[\s\S]*if \(imported > 0\) \{[\s\S]*notify_user\(L"快捷收藏"/.test(main) ||
    /std::to_wstring\(imported \+ duplicates\)/.test(main)) {
  throw new Error('duplicate quick collect still emits a success notification');
}
if (!/configured_window_hotkey[\s\S]*apply_hotkey\([\s\S]*"Ctrl\+Alt\+N"/.test(main) ||
    !/configured_quick_collect_hotkey[\s\S]*apply_hotkey\([\s\S]*"Ctrl\+Alt\+M"/.test(main)) {
  throw new Error('custom startup hotkeys do not fall back to defaults');
}
if (/callbacks\.hotkey_changed[\s\S]{0,300}notify_user/.test(main) ||
    /callbacks\.quick_collect_hotkey_changed[\s\S]{0,300}notify_user/.test(main)) {
  throw new Error('settings hotkey conflicts still emit system notifications');
}

console.log('WEBUI_SETTINGS_RESPONSIVENESS=PASS');
