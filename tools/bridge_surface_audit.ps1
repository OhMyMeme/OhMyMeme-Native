param(
    [string]$Repository = (Split-Path -Parent $PSScriptRoot)
)

$ErrorActionPreference = "Stop"
$contractPath = Join-Path $Repository "contracts\artifacts\python-contract.json"
$mainPath = Join-Path $Repository "src\main.cpp"
$sourceDirectory = Join-Path $Repository "src"

$contract = Get-Content -LiteralPath $contractPath -Raw -Encoding UTF8 |
    ConvertFrom-Json
$methods = @(
    $contract.api.JsApi + $contract.api.SettingsApi |
        ForEach-Object name |
        Sort-Object -Unique
)
$removedGroupingMethods = @(
    "create_subcollection",
    "get_child_collections"
)
$removedQqSyncMethods = @(
    "qqnt_sync_now",
    "qqnt_get_sync_status"
)
$methods = @($methods | Where-Object {
        $_ -notin $removedGroupingMethods -and
        $_ -notin $removedQqSyncMethods
    })
$source = @(
    Get-ChildItem -LiteralPath $sourceDirectory -Filter "*.cpp" -File |
        ForEach-Object {
            Get-Content -LiteralPath $_.FullName -Raw -Encoding UTF8
        }
) -join "`n"

$missingMethods = @()
foreach ($method in $methods) {
    $pattern = 'bridge\s*\.bind\s*\(\s*"' +
        [regex]::Escape($method) + '"'
    if ($source -notmatch $pattern) {
        $missingMethods += $method
    }
}
$nativeFeatureMethods = @(
    "list_memes_for_grouping",
    "create_collection_with_memes",
    "get_meme_collections",
    "move_meme_to_collection"
)
$missingNativeFeatureMethods = @()
foreach ($method in $nativeFeatureMethods) {
    $pattern = 'bridge\s*\.bind\s*\(\s*"' +
        [regex]::Escape($method) + '"'
    if ($source -notmatch $pattern) {
        $missingNativeFeatureMethods += $method
    }
}
$presentRemovedGroupingMethods = @()
foreach ($method in $removedGroupingMethods) {
    $pattern = 'bridge\s*\.bind\s*\(\s*"' +
        [regex]::Escape($method) + '"'
    if ($source -match $pattern) {
        $presentRemovedGroupingMethods += $method
    }
}
$presentRemovedQqSyncMethods = @()
foreach ($method in $removedQqSyncMethods) {
    $pattern = 'bridge\s*\.bind\s*\(\s*"' +
        [regex]::Escape($method) + '"'
    if ($source -match $pattern) {
        $presentRemovedQqSyncMethods += $method
    }
}

$mainSource = Get-Content -LiteralPath $mainPath -Raw -Encoding UTF8
$mainStart = $mainSource.IndexOf("void bind_main_methods")
$settingsStart = $mainSource.IndexOf("void bind_settings_methods")
$webviewStart = $mainSource.IndexOf("HRESULT initialize_webview")
if ($mainStart -lt 0 -or $settingsStart -le $mainStart -or
    $webviewStart -le $settingsStart) {
    throw "Unable to locate bridge composition functions."
}
$mainBlock = $mainSource.Substring($mainStart, $settingsStart - $mainStart)
$settingsBlock = $mainSource.Substring(
    $settingsStart,
    $webviewStart - $settingsStart
)
$mainBinders = @(
    "bind_startup_api",
    "bind_data_api",
    "bind_input_api",
    "bind_network_api",
    "bind_sync_api",
    "bind_clipboard_output_api",
    "bind_external_drag_api",
    "bind_settings_api",
    "bind_update_api",
    "bind_window_methods"
)
$settingsBinders = @(
    "bind_settings_api",
    "bind_input_api",
    "bind_network_api",
    "bind_sync_api",
    "bind_qqnt_api",
    "bind_adb_import_api",
    "bind_update_api",
    "bind_window_methods"
)
$missingMainBinders = @(
    $mainBinders | Where-Object { $mainBlock -notmatch [regex]::Escape($_) }
)
$missingSettingsBinders = @(
    $settingsBinders |
        Where-Object { $settingsBlock -notmatch [regex]::Escape($_) }
)
$mainOwnsSettingsMethods =
    $mainBlock -match 'bind_sync_api\([^;]+false,\s*true(?:,|\))' -or
    $mainBlock -match 'choose_log_output'
$settingsFlagsOk =
    $settingsBlock -match 'bind_sync_api\([^;]+false,\s*true(?:,|\))' -and
    $settingsBlock -match 'choose_log_output' -and
    $settingsBlock -match 'input_callbacks,\s*false' -and
    $mainBlock -match 'SettingsApiSurface::Main' -and
    $settingsBlock -match 'SettingsApiSurface::Settings' -and
    $mainSource -match 'WindowApiSurface::Main' -and
    $mainSource -match 'WindowApiSurface::Settings'

$result = [ordered]@{
    global_methods_complete = $missingMethods.Count -eq 0
    missing_methods = $missingMethods
    removed_grouping_methods_absent =
        $presentRemovedGroupingMethods.Count -eq 0
    present_removed_grouping_methods = $presentRemovedGroupingMethods
    removed_qq_sync_methods_absent = $presentRemovedQqSyncMethods.Count -eq 0
    present_removed_qq_sync_methods = $presentRemovedQqSyncMethods
    native_feature_methods_complete = $missingNativeFeatureMethods.Count -eq 0
    missing_native_feature_methods = $missingNativeFeatureMethods
    main_binders_complete = $missingMainBinders.Count -eq 0
    missing_main_binders = $missingMainBinders
    settings_binders_complete = $missingSettingsBinders.Count -eq 0
    missing_settings_binders = $missingSettingsBinders
    main_settings_duplicates_absent = -not $mainOwnsSettingsMethods
    settings_ownership_flags_ok = $settingsFlagsOk
}
$result | ConvertTo-Json -Depth 4
if ($result.Values -contains $false) {
    exit 1
}
