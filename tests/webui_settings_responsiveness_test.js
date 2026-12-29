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
if (!/id="suggestion-index-progress"/.test(html) ||
    !/items_done/.test(html) ||
    !/index_state/.test(main)) {
  throw new Error('suggestion model and index progress are not reported separately');
}
if (!/items_per_minute/.test(html) || !/remaining/.test(html) ||
    !/current_file/.test(html) || !/failures/.test(html) ||
    !/multimodal_build_progress/.test(main) ||
    !/multimodal_active_version/.test(main)) {
  throw new Error('suggestion index progress omits multimodal build detail');
}
if (!/model_installed/.test(main) || !/model_id/.test(html) ||
    !/published_multimodal_contract/.test(main) ||
    /const legacy = progress\.model_installed/.test(html) ||
    !/const multimodal = progress\.model_installed/.test(html)) {
  throw new Error('suggestion settings do not expose authoritative model state');
}
if (!/model_asset_status/.test(main) ||
    !/runtime_text_model_id/.test(main) ||
    !/runtime_text_installed/.test(main) ||
    !/runtime_text_indexed/.test(main) ||
    !/runtime_text_resident/.test(main) ||
    !/runtime_text_provider/.test(main) ||
    !/suggestion-model-asset-status/.test(html)) {
  throw new Error('multimodal model asset readiness is not exposed');
}
if (!/suggestion-model-residency/.test(html) ||
    !/models_resident/.test(html)) {
  throw new Error('settings do not show whether build models remain resident');
}
for (const field of ['asset_state', 'session_state', 'candidate_state',
  'published_state', 'state_source']) {
  if (!main.includes(field) || !html.includes(field)) {
    throw new Error(`truthful suggestion state omits ${field}`);
  }
}
if (/build_stage[^\n]*==\s*"idle"[\s\S]{0,160}"visual_encoding"/.test(main)) {
  throw new Error('idle database state is still forged as visual encoding');
}
for (const field of ['provider_inventory', 'provider_by_stage',
  'provider_fallbacks', 'provider_error', 'cuda_device_name',
  'cuda_device_memory_mb']) {
  if (!main.includes(field)) {
    throw new Error(`suggestion provider diagnostics omit ${field}`);
  }
}
if (!/formatSuggestionProviders\(progress\)/.test(html) ||
    !/progress\?\.provider_by_stage/.test(html) ||
    !/progress\?\.provider_error/.test(html)) {
  throw new Error('settings do not distinguish mixed provider execution');
}
if (!/suggestion-dictionary-version/.test(html) ||
    !/dictionary_version/.test(html)) {
  throw new Error('settings do not show the active dictionary version');
}
if (!/"diagnostics"/.test(main) ||
    !/suggestion-diagnostics/.test(html) ||
    !/stale_revisions/.test(html) ||
    !/shownCount \* 1000 \/ triggerCount/.test(html) ||
    !/recall_empty/.test(main) || !/filtered_empty/.test(main) ||
    !/insert_failed/.test(main)) {
  throw new Error('suggestion runtime diagnostics are not exposed');
}
if (!/ExecuteScript\([\s\S]*getSettings\(\)/.test(main)) {
  throw new Error('settings window reuse does not refresh persisted settings');
}
if (!/function onNativeWindowVisibilityChanged\(visible\)/.test(html) ||
    !/clearSuggestionModelPolling\(\)/.test(html) ||
    !/suggestionWindowVisible/.test(html)) {
  throw new Error('hidden Settings window continues suggestion progress polling');
}
if (!/downloading \|\| building \? 500 : 2000/.test(html)) {
  throw new Error('suggestion progress polling cadence is too aggressive');
}
if (!/onNativeWindowVisibilityChanged\(true\)/.test(main) ||
    !/onNativeWindowVisibilityChanged\(false\)/.test(main)) {
  throw new Error('native Settings visibility is not forwarded to WebUI');
}
if (!/await loadWeChatSyncAccounts\(/.test(html) ||
    !/describeWeChatBlocked\(source/.test(html)) {
  throw new Error('WeChat sync does not re-probe and explain blocked states');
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
if (!/sortSavePromise/.test(index) ||
    !/await sortSavePromise/.test(index)) {
  throw new Error('sort exit does not wait for the persisted reorder');
}

console.log('WEBUI_SETTINGS_RESPONSIVENESS=PASS');
