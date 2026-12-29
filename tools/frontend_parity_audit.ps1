param(
    [string]$NativeRepository = (Split-Path -Parent $PSScriptRoot),
    [string]$PythonRepository = $env:OHMYMEME_PYTHON_REPOSITORY,
    [ValidateSet('', 'VisibleTitle')]
    [string]$NegativeProbe = ''
)

$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($PythonRepository)) {
    $repositoryParent = Split-Path -Parent $NativeRepository
    $pythonCandidates = @(
        Get-ChildItem -LiteralPath $repositoryParent -Directory |
            Where-Object {
                $_.FullName -ne $NativeRepository -and
                (Test-Path -LiteralPath (
                    Join-Path $_.FullName "src\webui\index.html"
                )) -and
                (Test-Path -LiteralPath (
                    Join-Path $_.FullName "src\webui\settings.html"
                )) -and
                (Test-Path -LiteralPath (
                    Join-Path $_.FullName "src\webui.py"
                ))
            }
    )
    if ($pythonCandidates.Count -ne 1) {
        throw (
            "Unable to identify the Python repository. Set " +
            "OHMYMEME_PYTHON_REPOSITORY or pass -PythonRepository. " +
            "Candidates found: $($pythonCandidates.Count)."
        )
    }
    $PythonRepository = $pythonCandidates[0].FullName
}

$NativeRepository = (Resolve-Path -LiteralPath $NativeRepository).Path
$PythonRepository = (Resolve-Path -LiteralPath $PythonRepository).Path
$nativeWebUi = Join-Path $NativeRepository "resources\webui"
$pythonWebUi = Join-Path $PythonRepository "src\webui"
$nativeIndexPath = Join-Path $nativeWebUi "index.html"
$pythonIndexPath = Join-Path $pythonWebUi "index.html"
$nativeSettingsPath = Join-Path $nativeWebUi "settings.html"
$pythonSettingsPath = Join-Path $pythonWebUi "settings.html"
$nativeMainPath = Join-Path $NativeRepository "src\main.cpp"
$nativeExternalDragPath = Join-Path $NativeRepository "src\external_drag.cpp"
$nativeIndex = Get-Content -LiteralPath $nativeIndexPath -Raw -Encoding UTF8
$pythonIndex = Get-Content -LiteralPath $pythonIndexPath -Raw -Encoding UTF8
$nativeSettings = Get-Content -LiteralPath $nativeSettingsPath -Raw -Encoding UTF8
$pythonSettings = Get-Content -LiteralPath $pythonSettingsPath -Raw -Encoding UTF8
$nativeMain = Get-Content -LiteralPath $nativeMainPath -Raw -Encoding UTF8
$nativeExternalDrag = Get-Content -LiteralPath $nativeExternalDragPath -Raw `
    -Encoding UTF8

if ($NegativeProbe -eq 'VisibleTitle') {
    $nativeIndex = $nativeIndex.Replace(
        '<title>OhMyMeme</title>',
        '<title>OhMyMeme parity negative probe</title>'
    )
    $nativeSettings = $nativeSettings.Replace(
        '<title>设置 - OhMyMeme</title>',
        '<title>设置 - OhMyMeme parity negative probe</title>'
    )
}

function Get-TextSha256 {
    param([string]$Content)

    $sha256 = [Security.Cryptography.SHA256]::Create()
    try {
        return [BitConverter]::ToString(
            $sha256.ComputeHash([Text.Encoding]::UTF8.GetBytes($Content))
        ).Replace('-', '')
    } finally {
        $sha256.Dispose()
    }
}

$transformationFailures = @()

function Invoke-AllowlistedTransformation {
    param(
        [pscustomobject]$Transformation,
        [string]$Content
    )

    $matches = [regex]::Matches($Content, $Transformation.Pattern)
    $matchedHash = if ($matches.Count -eq 1) {
        Get-TextSha256 $matches[0].Value
    } else {
        ''
    }
    $replacementHash = Get-TextSha256 $Transformation.Replacement
    if ($matchedHash -ne $Transformation.SourceSha256 -or
        $replacementHash -ne $Transformation.ReplacementSha256 -or
        $matches.Count -ne $Transformation.ExpectedMatches) {
        $script:transformationFailures += (
            $Transformation.Name + ': exact allowlist transformation failed ' +
            '(page=' + $Transformation.Page +
            ', matches=' + $matches.Count +
            ', source_sha256=' + $matchedHash +
            ', replacement_sha256=' + $replacementHash + ')'
        )
        return $Content
    }
    return [regex]::Replace(
        $Content,
        $Transformation.Pattern,
        [Text.RegularExpressions.MatchEvaluator]{
            param($match)
            $Transformation.Replacement
        },
        1
    )
}

function Get-ExactSection {
    param(
        [string]$Content,
        [string]$StartMarker,
        [string]$EndMarker
    )

    $startIndex = if ([string]::IsNullOrEmpty($StartMarker)) {
        0
    } else {
        $Content.IndexOf($StartMarker, [StringComparison]::Ordinal)
    }
    if ($startIndex -lt 0) {
        throw "Allowlist start marker is missing: $StartMarker"
    }
    $endIndex = if ([string]::IsNullOrEmpty($EndMarker)) {
        $Content.Length
    } else {
        $Content.IndexOf(
            $EndMarker,
            $startIndex + [Math]::Max(1, $StartMarker.Length),
            [StringComparison]::Ordinal
        )
    }
    if ($endIndex -lt 0) {
        throw "Allowlist end marker is missing: $EndMarker"
    }
    return $Content.Substring($startIndex, $endIndex - $startIndex)
}

function New-AllowlistedSectionTransformation {
    param(
        [string]$Name,
        [string]$Page,
        [string]$NativeContent,
        [string]$PythonContent,
        [string]$StartMarker,
        [string]$EndMarker,
        [string]$SourceSha256,
        [string]$ReplacementSha256
    )

    $source = Get-ExactSection $NativeContent $StartMarker $EndMarker
    $replacement = Get-ExactSection $PythonContent $StartMarker $EndMarker
    return [pscustomobject]@{
        Name = $Name
        Page = $Page
        Pattern = [regex]::Escape($source)
        Replacement = $replacement
        ExpectedMatches = 1
        SourceSha256 = $SourceSha256
        ReplacementSha256 = $ReplacementSha256
    }
}

$normalizedSettings = $nativeSettings
$groupingParagraphPattern =
    '(?s)<select id="s-grouping-mode">.*?</select>\s*</div>\s*' +
    '<p[^>]*>(.*?)</p>'
$nativeGroupingParagraph = [regex]::Match(
    $normalizedSettings,
    $groupingParagraphPattern
)
$pythonGroupingParagraph = [regex]::Match(
    $pythonSettings,
    $groupingParagraphPattern
)
$settingsGroupingFeatureOk = $false
if ($nativeGroupingParagraph.Success) {
    $descriptionBytes = [Text.Encoding]::UTF8.GetBytes(
        $nativeGroupingParagraph.Groups[1].Value
    )
    $descriptionHash = [Security.Cryptography.SHA256]::Create()
    try {
        $actualDescriptionHash = [BitConverter]::ToString(
            $descriptionHash.ComputeHash($descriptionBytes)
        ).Replace('-', '')
        $settingsGroupingFeatureOk =
            $actualDescriptionHash -eq
            '7903AB0BFADC0282C596E045CDB2231DA9830636FD61A293D2176B4B6C90A0A9'
    } finally {
        $descriptionHash.Dispose()
    }
}
$normalizedSettingsComparison = $normalizedSettings -replace "`r`n", "`n"
$pythonSettingsComparison = $pythonSettings -replace "`r`n", "`n"

function Remove-ExactNativeSettingsAddition {
    param(
        [string]$Name,
        [string]$Source,
        [string]$Replacement = '',
        [int]$ExpectedMatches = 1
    )

    $matches = [regex]::Matches(
        $script:normalizedSettingsComparison,
        [regex]::Escape($Source)
    )
    if ($matches.Count -ne $ExpectedMatches) {
        $script:transformationFailures += (
            $Name + ': exact native-only normalization failed ' +
            '(page=settings.html, matches=' + $matches.Count + ')'
        )
        return
    }
    $script:normalizedSettingsComparison =
        $script:normalizedSettingsComparison.Replace($Source, $Replacement)
}

$triggerStrategyMarkup = @'
      <label class="check-row" style="gap:8px">
        触发策略
        <select id="s-suggestion-trigger-strategy" style="flex:1">
          <option value="conservative">保守</option>
          <option value="balanced">均衡</option>
          <option value="aggressive">积极</option>
        </select>
      </label>
'@
Remove-ExactNativeSettingsAddition `
    -Name 'settings_suggestion_trigger_strategy_markup' `
    -Source ($triggerStrategyMarkup -replace "`r`n", "`n")

$triggerStrategyLoad = @'
  const suggestionTriggerStrategy = document.getElementById('s-suggestion-trigger-strategy');
'@
Remove-ExactNativeSettingsAddition `
    -Name 'settings_suggestion_trigger_strategy_load_binding' `
    -Source ($triggerStrategyLoad -replace "`r`n", "`n") `
    -ExpectedMatches 2

$triggerStrategyApply = @'
  if (suggestionTriggerStrategy) suggestionTriggerStrategy.value =
    ['conservative', 'balanced', 'aggressive'].includes(s.suggestion_trigger_strategy)
      ? s.suggestion_trigger_strategy : 'balanced';
'@
Remove-ExactNativeSettingsAddition `
    -Name 'settings_suggestion_trigger_strategy_load_apply' `
    -Source ($triggerStrategyApply -replace "`r`n", "`n")
Remove-ExactNativeSettingsAddition `
    -Name 'settings_suggestion_trigger_strategy_reset_apply' `
    -Source ($triggerStrategyApply.Replace('  if', '    if').Replace("`n    [", "`n      [").Replace("`n      ?", "`n        ?") -replace "`r`n", "`n")

$triggerStrategySave = @'
  const suggestion_trigger_strategy = document.getElementById('s-suggestion-trigger-strategy')?.value || 'balanced';
'@
Remove-ExactNativeSettingsAddition `
    -Name 'settings_suggestion_trigger_strategy_save_binding' `
    -Source ($triggerStrategySave -replace "`r`n", "`n")
Remove-ExactNativeSettingsAddition `
    -Name 'settings_suggestion_trigger_strategy_save_value' `
    -Source '    wechat_native_suggestion_disabled, suggestion_trigger_strategy,' `
    -Replacement '    wechat_native_suggestion_disabled,'

$enhancedDiagnostics = @'
    const triggerCount = diagnostics.triggers || 0;
    const shownCount = diagnostics.shown || 0;
    const showRate = triggerCount > 0
      ? Math.round(shownCount * 1000 / triggerCount) / 10 : 0;
'@
Remove-ExactNativeSettingsAddition `
    -Name 'settings_suggestion_diagnostic_denominators' `
    -Source ($enhancedDiagnostics -replace "`r`n", "`n")

$enhancedDiagnosticSuffix = @'
      ' / 过期 ' + (diagnostics.stale_revisions || 0) +
      ' / 无目标 ' + (diagnostics.no_targets || 0) +
      ' / 无文本事件 ' + (diagnostics.no_text_events || 0) +
      ' / 未触发 ' + (diagnostics.no_triggers || 0) +
      ' / 召回空 ' + (diagnostics.recall_empty || 0) +
      ' / 过滤空 ' + (diagnostics.filtered_empty || 0) +
      ' / 展示失败 ' + (diagnostics.show_failed || 0) +
      ' / 已展示 ' + shownCount + '/' + triggerCount +
      ' (' + showRate + '%)' +
      ' / 插入失败 ' + (diagnostics.insert_failed || 0);
'@
Remove-ExactNativeSettingsAddition `
    -Name 'settings_suggestion_diagnostic_funnel' `
    -Source ($enhancedDiagnosticSuffix -replace "`r`n", "`n") `
    -Replacement "      ' / 过期 ' + (diagnostics.stale_revisions || 0);"

$uploadPattern =
    'method:\s*''POST'',\s*headers:\s*\{\s*' +
    '''Content-Type'':\s*''application/json'',\s*' +
    '''X-OhMyMeme-Token'':\s*window\.__OHMYMEME_UPLOAD_TOKEN__' +
    '\s*\|\|\s*'''',\s*\},'
$uploadReplacement =
    "method: 'POST', headers: { 'Content-Type': 'application/json' },"
$uploadMatches = [regex]::Matches($nativeIndex, $uploadPattern).Count
$normalizedIndex = $nativeIndex
$normalizedIndexComparison = $normalizedIndex -replace "`r`n", "`n"
$pythonIndexComparison = $pythonIndex -replace "`r`n", "`n"

$allowedDifferenceTransformations = @(
    New-AllowlistedSectionTransformation `
        -Name 'settings_window_rounding_and_native_css' `
        -Page 'settings.html' -NativeContent $normalizedSettingsComparison `
        -PythonContent $pythonSettingsComparison -StartMarker '' `
        -EndMarker '<body>' `
        -SourceSha256 '72A6F7719FC611DF5CB9E82A3051797718454B3BC9D1907BC65C3D56EE32135C' `
        -ReplacementSha256 'D417C4C4DBE58B9E713722C0DFDDB46093DF7E3B5F88A80DD7DBB836DC92403E'
    New-AllowlistedSectionTransformation `
        -Name 'settings_hidden_groups_notifications_wechat_markup' `
        -Page 'settings.html' -NativeContent $normalizedSettingsComparison `
        -PythonContent $pythonSettingsComparison -StartMarker '<body>' `
        -EndMarker '<script>' `
        -SourceSha256 'CB7559EFE1F8DFE8F975AFDCCC34532853E4F5EC02807E6EEBA3799659726674' `
        -ReplacementSha256 'CCD573681997E04B67378E801ECE9CF54A6599BB455D306D1DF5F48D9A8075E8'
    New-AllowlistedSectionTransformation `
        -Name 'settings_hotkeys_and_native_bridge' `
        -Page 'settings.html' -NativeContent $normalizedSettingsComparison `
        -PythonContent $pythonSettingsComparison -StartMarker '<script>' `
        -EndMarker 'async function checkConnectivity()' `
        -SourceSha256 'C114EAD4BED778BC9723013725B039B2D6EE0F01850EB81300E38303982D47A3' `
        -ReplacementSha256 '33B2920306BFC89D8A204E300DD15BC3140AB8B52D22A89E2D019820E132BC72'
    New-AllowlistedSectionTransformation `
        -Name 'settings_sync_and_wechat_capability' `
        -Page 'settings.html' -NativeContent $normalizedSettingsComparison `
        -PythonContent $pythonSettingsComparison `
        -StartMarker 'async function checkConnectivity()' `
        -EndMarker 'async function startQQNTWizard()' `
        -SourceSha256 '4171F9C3EE4CFF7F8FC9EFAB69ABC1EE9DC0E0F93D2A2B8A7C1ECC6C0D835B83' `
        -ReplacementSha256 '4483B91188D3A5E7AD24C81CC9F14DFAED0EF9CE6D240DFBE623F1FEB6E8B84E'
    New-AllowlistedSectionTransformation `
        -Name 'settings_qq_wechat_native_workflows' `
        -Page 'settings.html' -NativeContent $normalizedSettingsComparison `
        -PythonContent $pythonSettingsComparison `
        -StartMarker 'async function startQQNTWizard()' -EndMarker '' `
        -SourceSha256 '9F8D87ABB9A9EAE4D29501ECCAD517104D3DE995CBBA0BE3FB91A9DCFF65365B' `
        -ReplacementSha256 '62D4B72AD33FD01AEE77B65C17F299F19FD0AC13FD4E7135718F5A1878E3A87D'
    New-AllowlistedSectionTransformation `
        -Name 'index_window_rounding_colbar_css' `
        -Page 'index.html' -NativeContent $normalizedIndexComparison `
        -PythonContent $pythonIndexComparison -StartMarker '' `
        -EndMarker '<body>' `
        -SourceSha256 '05ED049BE2B41D6EA367344CC1335E0B205AA6DF0C62E9F0453EAF2920A385D5' `
        -ReplacementSha256 'C2D88B9EF3914DC8067088BABCED2C3190A8507C5D6BDE860F890BCBF48186C5'
    New-AllowlistedSectionTransformation `
        -Name 'index_grouping_sort_import_markup' `
        -Page 'index.html' -NativeContent $normalizedIndexComparison `
        -PythonContent $pythonIndexComparison -StartMarker '<body>' `
        -EndMarker '<script>' `
        -SourceSha256 'D4E6CDBCD4874CFDE1983531C9715E507E27F716369EC84F6E314182E94B0A85' `
        -ReplacementSha256 '694F7B266095BDC6C840431C3D8B2D4111ECDDF038CCE86DCAFFADA4BE065DF1'
    New-AllowlistedSectionTransformation `
        -Name 'index_group_sort_colbar_drag_logic' `
        -Page 'index.html' -NativeContent $normalizedIndexComparison `
        -PythonContent $pythonIndexComparison -StartMarker '<script>' `
        -EndMarker 'async function importLocal()' `
        -SourceSha256 '4614C30BCD1A8F48FF271E195D5060F55DB30BB379A40EFFFDB7DD039BAA8891' `
        -ReplacementSha256 '18E26C42BF13079B80EAA5E6E51D4481E91E36F770190912D7F55F3913CADCE5'
    New-AllowlistedSectionTransformation `
        -Name 'index_external_import_drop_sync_bridge' `
        -Page 'index.html' -NativeContent $normalizedIndexComparison `
        -PythonContent $pythonIndexComparison `
        -StartMarker 'async function importLocal()' `
        -EndMarker 'function openSettings()' `
        -SourceSha256 'E8FE7C20B994CFE483013766F65909B85C329915F630B6FC9D153A99DE3EA4BA' `
        -ReplacementSha256 '5E79A11DEC345C248757A63F2220DBC24D67453D69D25C64363FAE52AE6E1EC8'
    New-AllowlistedSectionTransformation `
        -Name 'index_native_window_bridge_startup' `
        -Page 'index.html' -NativeContent $normalizedIndexComparison `
        -PythonContent $pythonIndexComparison `
        -StartMarker 'function openSettings()' -EndMarker '' `
        -SourceSha256 'F91CC207C16D2DB0347483B9201A90916756C309EEC15BB3889CBE190CDEE206' `
        -ReplacementSha256 '147B3692C4FF5EEEF6CB0511A84F6784B13BB4D3F475D12060DB1E6364579946'
)
foreach ($transformation in $allowedDifferenceTransformations) {
    if ($transformation.Page -eq 'settings.html') {
        $normalizedSettingsComparison = Invoke-AllowlistedTransformation `
            $transformation $normalizedSettingsComparison
    } elseif ($transformation.Page -eq 'index.html') {
        $normalizedIndexComparison = Invoke-AllowlistedTransformation `
            $transformation $normalizedIndexComparison
    }
}

$startupMarkers = @(
    "const data = await api('get_init_data')",
    "setTimeout(async () => {",
    "await api('rescan_cache')",
    "await api('run_auto_sync')",
    "await checkUpdateAndPrompt()",
    "}, 300)"
)
$startupPositions = @()
$cursor = 0
foreach ($marker in $startupMarkers) {
    $position = $nativeIndex.IndexOf($marker, $cursor)
    $startupPositions += $position
    if ($position -ge 0) {
        $cursor = $position + $marker.Length
    }
}
$startupOrderOk = @($startupPositions | Where-Object { $_ -lt 0 }).Count -eq 0
$dragCoordinatesOk =
    $nativeIndex -match 'e\.screenX' -and
    $nativeIndex -match 'e\.screenY' -and
    $nativeIndex -notmatch 'dragState\s*=\s*\{\s*sx:\s*e\.clientX'
$quickCollectBody = [regex]::Match(
    $nativeMain,
    '(?s)void run_quick_collect\(\) \{.*?(?=\r?\nvoid add_tray_icon\(\))'
).Value
$quickCollectRefreshOk =
    $quickCollectBody -match
        'PostMessageW\(main_context->window,\s*kRefreshDataMessage,\s*0,\s*0\)'
$hotkeyCaptureSwitchOk =
    $nativeSettings -match 'let activeHotkeyCapture\s*=\s*null' -and
    $nativeSettings -match 'function cancelHotkeyCapture\(' -and
    $nativeSettings -match
        '(?s)function startHotkeyCapture\(input\).*?cancelHotkeyCapture\(\)'
$hotkeyConflictPromptOk =
    $nativeSettings -match 'hotkey_conflict' -and
    $nativeSettings -match 'showHotkeyRegistrationError'
$hotkeyImmediateApplyOk =
    $nativeSettings -match 'async function applyCapturedHotkey\(' -and
    $nativeSettings -match
        '(?s)applyCapturedHotkey\(input,\s*originalValue\).*?save_settings'
$hotkeyOccupiedCaptureFallbackOk =
    $nativeSettings -match
        "document\.addEventListener\('keyup',\s*handler,\s*true\)" -and
    $nativeSettings -match
        "document\.removeEventListener\('keyup',\s*handler,\s*true\)"
$syncBackgroundDispatchOk =
    $nativeMain -match '(read_bridge|async_bridge)\.get\(\)' -and
    $nativeMain -match 'dispatcher->dispatch' -and
    $nativeSettings -match 'setInterval\(async \(\) => \{' -and
    $nativeSettings -match 'function hideSyncProgress\(' -and
    $nativeSettings -match "await api\(method\)"
$frontendErrorLoggingOk =
    $nativeIndex -match "window\.addEventListener\('error'" -and
    $nativeIndex -match "window\.addEventListener\('unhandledrejection'" -and
    $nativeSettings -match "window\.addEventListener\('error'" -and
    $nativeSettings -match "window\.addEventListener\('unhandledrejection'"
$collectionManagementMenuOk =
    $nativeIndex -match 'id="collection-ctx-menu"' -and
    $nativeIndex -match 'data-action="hide-collection"' -and
    $nativeIndex -match 'data-action="rename-collection"' -and
    $nativeIndex -match 'data-action="delete-collection"'
$memeMembershipMenuOk =
    $nativeIndex -match 'data-action="copy-collection"' -and
    $nativeIndex -match 'data-action="remove-collection"' -and
    $nativeIndex -match 'copy_meme_to_collection' -and
    $nativeIndex -match 'remove_from_collection'
$collectionDropRoutingOk =
    $nativeIndex -match 'collection-drop-target' -and
    $nativeIndex -match 'copyMemeToCollection' -and
    $nativeIndex -match 'begin_external_drag'
$collectionSortModeOk =
    $nativeIndex -match 'id="sort-mode-btn"' -and
    $nativeIndex -match 'reorder_collection_members' -and
    $nativeIndex -notmatch 'className = ''sort-handle'''
$collectionSortFilterExitOk =
    $nativeIndex -match 'function exitSortMode\(' -and
    $nativeIndex -match 'function onSearch\(\)\s*\{\s*exitSortMode\(\)' -and
    $nativeIndex -match 'function toggleTag\(tag\)[\s\S]*?exitSortMode\(\);[\s\S]*?renderTags\(\);'
$collectionMoveSourceFixedOk =
    $nativeIndex -match 'async function showMoveDialog\(meme\)' -and
    $nativeIndex -match 'const sourceId = activeCollection;' -and
    $nativeIndex -notmatch 'id="move-source"'
$collectionContextEscapeOk =
    $nativeIndex -match "getElementById\('ctx-menu'\)\?\.classList\.contains\('show'\)" -and
    $nativeIndex -match "getElementById\('collection-ctx-menu'\)\?\.classList\.contains\('show'\)"
$hiddenCollectionSettingsOk =
    $nativeSettings -match 'id="s-hidden-collections"' -and
    $nativeSettings -match 'get_hidden_collections' -and
    $nativeSettings -match 'set_collection_hidden'
$externalImportIntentOk =
    $nativeIndex -match 'function classifyExternalImageDrop\(' -and
    $nativeIndex -match 'dragState\.intent' -and
    $nativeIndex -match "intent === 'external-import'" -and
    $nativeIndex -match "window\.addEventListener\('blur'.*clearDragState" -and
    $nativeIndex -match "document\.addEventListener\('pointercancel'.*clearDragState" -and
    $nativeIndex -notmatch "document\.addEventListener\('dragenter',\s*\(e\) => \{\s*e\.preventDefault\(\);\s*dragCounter\+\+"
$hiddenCollectionShowRefreshOk =
    $nativeSettings -match 'async function refreshHiddenCollections\(' -and
    $nativeSettings -match 'hidden-collection-error' -and
    $nativeSettings -match 'retryHiddenCollections' -and
    $nativeMain -match 'refreshHiddenCollections\(\)'
$systemCollectionSortOk =
    $nativeIndex -match "api\('get_sortable_memes', activeCollection\)" -and
    $nativeIndex -match "api\('reorder_system_memes', activeCollection" -and
    $nativeIndex -match 'current\?\.can_sort'
$liveReorderOk =
    ($nativeIndex -match 'sort-drag-ghost' -and
     $nativeIndex -match 'sort-placeholder' -and
     $nativeIndex -match 'function animateGridFlip\(' -and
     $nativeIndex -match 'function updateSortPlaceholder\(' -and
     $nativeIndex -match 'function updateSortAutoScroll\(' -and
     $nativeIndex -match 'requestAnimationFrame\(runSortAutoScroll\)' -and
     ($nativeIndex -match 'await refreshSortableMemes\(\).*sort save' -or
      $nativeIndex -match 'sortSavePromise'))
$sortActivationGuardOk =
    $nativeIndex -match "let sortActivationState = 'inactive'" -and
    $nativeIndex -match "sortActivationState = 'loading'[\s\S]*?await api\('get_sortable_memes'" -and
    $nativeIndex -match "sortActivationState !== 'inactive'"
$immutableCardDragSessionOk =
    $nativeIndex -match 'let cardDragSession = null' -and
    $nativeIndex -match "kind: sortingMode \? 'sort' : 'route'" -and
    $nativeIndex -notmatch 'let memeDrag = null' -and
    $nativeIndex -notmatch 'let externalDrag = null'
$sortExternalSendBlockedOk =
    $nativeIndex -match 'function beginCardExternalSend\(' -and
    $nativeIndex -match "session\.kind !== 'route'" -and
    $nativeIndex -match "sortActivationState !== 'inactive'"
$unifiedWholeCardRouteOk =
    $nativeIndex -match "grid\.addEventListener\('pointerdown'" -and
    $nativeIndex -match "document\.addEventListener\('pointermove'" -and
    $nativeIndex -match 'collectionDropTargetAt' -and
    $nativeIndex -match 'beginCardExternalSend'
$nativeHtmlDragDisabledOk =
    $nativeIndex -match 'card\.draggable = false' -and
    $nativeIndex -match 'img\.draggable = false' -and
    $nativeIndex -match '-webkit-user-drag:\s*none' -and
    $nativeIndex -match '\.meme-card[\s\S]*?user-select:\s*none'
$pointerDragCleanupOk =
    $nativeIndex -match 'setPointerCapture' -and
    $nativeIndex -match 'releasePointerCapture' -and
    $nativeIndex -match "document\.addEventListener\('pointerup'" -and
    $nativeIndex -match "document\.addEventListener\('pointercancel'"
$routeDragPreviewOk =
    $nativeIndex -match 'route-drag-ghost' -and
    $nativeIndex -match 'function beginRouteDragPreview\(' -and
    $nativeIndex -match 'function moveRouteDragPreview\(' -and
    $nativeIndex -match 'function clearRouteDragPreview\('
$nativeOleDragImageOk =
    $nativeExternalDrag -match 'IDragSourceHelper' -and
    $nativeExternalDrag -match 'InitializeFromBitmap' -and
    $nativeExternalDrag -match 'IWICBitmapDecoder' -and
    $nativeExternalDrag -match 'GUID_WICPixelFormat32bppPBGRA'
$externalFileDropNavigationBlockedOk =
    $nativeIndex -match 'function hasExternalFilePayload\(' -and
    $nativeIndex -match 'hasExternalFilePayload\(e\.dataTransfer\)[\s\S]*?e\.preventDefault\(\)[\s\S]*?e\.stopPropagation\(\)' -and
    $nativeMain -match 'add_NavigationStarting' -and
    $nativeMain -match 'is_allowed_webview_navigation'

$contractPath = Join-Path $NativeRepository `
    "contracts\artifacts\python-contract.json"
$contract = Get-Content -LiteralPath $contractPath -Raw -Encoding UTF8 |
    ConvertFrom-Json
$literalApiPattern = 'api\(\s*[''"]([^''"]+)[''"]'
$mainCalls = @(
    [regex]::Matches($nativeIndex, $literalApiPattern) |
        ForEach-Object { $_.Groups[1].Value } |
        Sort-Object -Unique
)
$settingsCalls = @(
    [regex]::Matches($nativeSettings, $literalApiPattern) |
        ForEach-Object { $_.Groups[1].Value } |
        Sort-Object -Unique
)
$mainContract = @($contract.api.JsApi | ForEach-Object { $_.name })
$settingsContract = @($contract.api.SettingsApi | ForEach-Object { $_.name })
$nativeOnlyMainMethods = @(
    "list_memes_for_grouping",
    "create_collection_with_memes",
    "get_meme_collections",
    "move_meme_to_collection",
    "copy_meme_to_collection",
    "remove_from_collection",
    "rename_collection",
    "set_collection_hidden",
    "reorder_collection_members",
    "get_sortable_memes",
    "reorder_system_memes",
    "import_folder",
    "cancel_sync",
    "get_meme_suggestion_semantics",
    "save_meme_suggestion_semantics"
)
$nativeOnlySettingsMethods = @(
    "get_hidden_collections",
    "set_collection_hidden",
    "inspect_wechat_environment",
    "pick_wechat_directory",
    "list_wechat_stickers",
    "import_wechat_stickers",
    "sync_wechat_stickers",
    "qqnt_refresh",
    "cancel_sync",
    "delete_suggestion_model",
    "rebuild_suggestion_index",
    "get_suggestion_model_progress",
    "cancel_suggestion_model_download",
    "stop_suggestion_index_build",
    "recheck_suggestion_build_resources",
    "release_suggestion_model_memory"
)
$unknownMainCalls = @(
    $mainCalls | Where-Object {
        $_ -notin $mainContract -and $_ -notin $nativeOnlyMainMethods
    }
)
$missingNativeFeatureCalls = @(
    $nativeOnlyMainMethods | Where-Object { $_ -notin $mainCalls }
)
$groupingFeatureOk =
    $nativeIndex -match 'showCreateGroupDialog' -and
    $nativeIndex -match 'data-action="move"' -and
    $nativeIndex -notmatch 'data-action="favorite"' -and
    $nativeIndex -notmatch 'data-action="add-to-subgroup"' -and
    $nativeIndex -notmatch 'data-action="delete-folder"' -and
    $nativeIndex -notmatch 'data-action="collection"' -and
    $nativeIndex -notmatch "case 'collection'" -and
    $nativeIndex -notmatch 'create_subcollection' -and
    $nativeIndex -notmatch 'get_child_collections' -and
    $nativeIndex -notmatch 'folder-card' -and
    $nativeIndex -notmatch '\bc\.children\b' -and
    $nativeIndex -match 'feature-modal' -and
    $nativeIndex -match 'selectDefaultCollection' -and
    $nativeIndex -match 'selectModeBaseCollection' -and
    $nativeIndex -match 'create_collection_with_memes' -and
    $nativeIndex -match 'move_meme_to_collection'
$folderImportOk =
    $nativeIndex -match 'async function importFolder\(' -and
    $nativeIndex -match "api\('import_folder'\)" -and
    $nativeIndex -match 'onclick="importFolder\(\)">导入文件夹</button>'
$unknownSettingsCalls = @(
    $settingsCalls | Where-Object {
        $_ -notin $settingsContract -and
        $_ -notin $nativeOnlySettingsMethods -and
        $_ -ne "delete_all_"
    }
)
$wechatInspectBody = [regex]::Match($nativeSettings, 'async function inspectWeChatProbe\(\) \{([\s\S]*?)\n\}').Groups[1].Value
$wechatWizardBody = [regex]::Match($nativeSettings, 'let wechat = \{([\s\S]*?)function wechatFinish').Groups[1].Value
$favoritesSyncBody = [regex]::Match($nativeSettings, 'async function favoritesSyncNow\(\) \{([\s\S]*?)\n\}').Groups[1].Value
$wechatImportGateBody = [regex]::Match($nativeSettings, 'function canImportWeChatSource\(source\) \{([\s\S]*?)\n\}').Groups[1].Value
$wechatSyncGateBody = [regex]::Match($nativeSettings, 'function canSyncWeChatSource\(source\) \{([\s\S]*?)\n\}').Groups[1].Value
$wechatSectionIndex = $nativeSettings.IndexOf('<div class="section" id="wechat-probe-section">')
$settingsBodyIndex = $nativeSettings.IndexOf('<div id="body">')
$settingsBottomIndex = $nativeSettings.IndexOf('<div id="bottom">')
$wechatUiContractOk =
    $wechatSectionIndex -gt $settingsBodyIndex -and
    $wechatSectionIndex -lt $settingsBottomIndex -and
    $nativeSettings -match 'id="btn-wechat-import"' -and
    $nativeSettings -notmatch 'id="btn-wechat-sync"' -and
    $nativeSettings -match 'id="s-wechat-auto-sync"' -and
    $nativeSettings -match 'id="s-wechat-sync-accounts"' -and
    $nativeSettings -match 'id="btn-favorites-sync-now"' -and
    $nativeSettings -match '>导入微信表情包</button>' -and
    $nativeSettings -match 'id="wechat-overlay"' -and
    $nativeSettings -match 'name="wechat-account"' -and
    $nativeSettings -match 'function startWeChatWizard\(' -and
    $nativeSettings -match 'function getWeChatSources\(' -and
    $nativeSettings -match 'function wechatNext\(' -and
    $nativeSettings -match 'function getWeChatSource\(' -and
    $nativeSettings -match "api\('list_wechat_stickers'" -and
    $nativeSettings -match "api\('sync_wechat_stickers'" -and
    $wechatInspectBody -notmatch "api\('import_wechat_stickers'" -and
    $wechatWizardBody -match '请选择要导入的微信账号' -and
    $wechatWizardBody -match '开始导入' -and
    $wechatWizardBody -match 'describeWeChatBlocked' -and
    $wechatWizardBody -match 'showToast' -and
    $favoritesSyncBody -match "api\('sync_wechat_stickers'" -and
    $favoritesSyncBody -notmatch "api\('qqnt_sync_now'"
$wechatCapabilityGateOk =
    $wechatImportGateBody -match "listed\.status === 'supported'" -and
    $wechatImportGateBody -notmatch 'complete' -and
    $wechatSyncGateBody -match 'canImportWeChatSource\(source\)' -and
    $wechatSyncGateBody -match 'listed\.complete === true' -and
    $wechatWizardBody -match 'if \(!wechat\.selected \|\| !canImportWeChatSource\(wechat\.selected\)\)' -and
    $wechatWizardBody -match "api\('import_wechat_stickers', wechat\.selected\.account\.path\)" -and
    $wechatWizardBody -notmatch 'canSyncWeChatSource' -and
    $nativeSettings -match 'async function loadWeChatSyncAccounts' -and
    $nativeSettings -match 'input\.disabled = !complete'
$qqAsyncSettingsContractOk =
    $nativeMain -match '"qqnt_check_env"' -and
    $nativeMain -match '"qqnt_refresh"' -and
    $nativeMain -match '"qqnt_pick_ini"' -and
    $nativeMain -match '"qqnt_pick_userdata"'
$qqSyncBody = [regex]::Match(
    $nativeSettings,
    'async function waitForQQSync\(status\) \{([\s\S]*?)\n\}'
).Groups[1].Value
$qqSyncTruthfulnessOk =
    $nativeSettings -match '只读导入当前 QQ 缓存' -and
    $nativeSettings -notmatch 's-qqnt-auto-sync' -and
    $nativeSettings -notmatch 's-qqnt-sync-accounts' -and
    $nativeSettings -notmatch "api\('qqnt_sync_now'" -and
    $nativeSettings -notmatch "api\('qqnt_get_sync_status'" -and
    $nativeSettings -notmatch 'function waitForQQSync\(' -and
    $nativeSettings -notmatch 'QQ 自动同步'

$nativeIconDirectory = Join-Path $NativeRepository "resources\icons"
$pythonIconDirectory = Join-Path $PythonRepository "src\resources"
$iconMatches = @{}
foreach ($name in @("icon.ico", "icon.png")) {
    $nativePath = Join-Path $nativeIconDirectory $name
    $pythonPath = Join-Path $pythonIconDirectory $name
    $iconMatches[$name] =
        (Get-FileHash -LiteralPath $nativePath -Algorithm SHA256).Hash -eq
        (Get-FileHash -LiteralPath $pythonPath -Algorithm SHA256).Hash
}

$result = [ordered]@{
    settings_matches_after_rounding_normalization =
        ($normalizedSettingsComparison -ceq $pythonSettingsComparison)
    settings_grouping_feature_contract_ok = $settingsGroupingFeatureOk
    index_matches_after_allowed_feature_normalization =
        ($normalizedIndexComparison -ceq $pythonIndexComparison)
    allowlist_transformation_failures = $transformationFailures
    grouping_feature_contract_ok = $groupingFeatureOk
    folder_import_contract_ok = $folderImportOk
    upload_token_patch_count = $uploadMatches
    startup_order_ok = $startupOrderOk
    drag_screen_coordinates_ok = $dragCoordinatesOk
    quick_collect_refresh_ok = $quickCollectRefreshOk
    hotkey_capture_switch_ok = $hotkeyCaptureSwitchOk
    hotkey_conflict_prompt_ok = $hotkeyConflictPromptOk
    hotkey_immediate_apply_ok = $hotkeyImmediateApplyOk
    hotkey_occupied_capture_fallback_ok = $hotkeyOccupiedCaptureFallbackOk
    sync_background_dispatch_ok = $syncBackgroundDispatchOk
    wechat_ui_contract_ok = $wechatUiContractOk
    wechat_capability_gate_ok = $wechatCapabilityGateOk
    qq_async_settings_contract_ok = $qqAsyncSettingsContractOk
    qq_sync_truthfulness_ok = $qqSyncTruthfulnessOk
    frontend_error_logging_ok = $frontendErrorLoggingOk
    collection_management_menu_ok = $collectionManagementMenuOk
    meme_membership_menu_ok = $memeMembershipMenuOk
    collection_drop_routing_ok = $collectionDropRoutingOk
    collection_sort_mode_ok = $collectionSortModeOk
    collection_sort_filter_exit_ok = $collectionSortFilterExitOk
    collection_move_source_fixed_ok = $collectionMoveSourceFixedOk
    collection_context_escape_ok = $collectionContextEscapeOk
    hidden_collection_settings_ok = $hiddenCollectionSettingsOk
    external_import_intent_ok = $externalImportIntentOk
    hidden_collection_show_refresh_ok = $hiddenCollectionShowRefreshOk
    system_collection_sort_ok = $systemCollectionSortOk
    live_reorder_ok = $liveReorderOk
    sort_activation_guard_ok = $sortActivationGuardOk
    immutable_card_drag_session_ok = $immutableCardDragSessionOk
    sort_external_send_blocked_ok = $sortExternalSendBlockedOk
    unified_whole_card_route_ok = $unifiedWholeCardRouteOk
    native_html_drag_disabled_ok = $nativeHtmlDragDisabledOk
    pointer_drag_cleanup_ok = $pointerDragCleanupOk
    route_drag_preview_ok = $routeDragPreviewOk
    native_ole_drag_image_ok = $nativeOleDragImageOk
    external_file_drop_navigation_blocked_ok =
        $externalFileDropNavigationBlockedOk
    unknown_main_api_calls = $unknownMainCalls
    missing_native_feature_calls = $missingNativeFeatureCalls
    unknown_settings_api_calls = $unknownSettingsCalls
    icon_ico_match = $iconMatches["icon.ico"]
    icon_png_match = $iconMatches["icon.png"]
}
$result | ConvertTo-Json -Depth 4
$failed =
    -not $result.settings_matches_after_rounding_normalization -or
    -not $result.index_matches_after_allowed_feature_normalization -or
    $result.allowlist_transformation_failures.Count -ne 0 -or
    -not $result.settings_grouping_feature_contract_ok -or
    -not $result.grouping_feature_contract_ok -or
    -not $result.folder_import_contract_ok -or
    $result.upload_token_patch_count -ne 1 -or
    -not $result.startup_order_ok -or
    -not $result.drag_screen_coordinates_ok -or
    -not $result.quick_collect_refresh_ok -or
    -not $result.hotkey_capture_switch_ok -or
    -not $result.hotkey_conflict_prompt_ok -or
    -not $result.hotkey_immediate_apply_ok -or
    -not $result.hotkey_occupied_capture_fallback_ok -or
    -not $result.sync_background_dispatch_ok -or
    -not $result.wechat_ui_contract_ok -or
    -not $result.wechat_capability_gate_ok -or
    -not $result.qq_async_settings_contract_ok -or
    -not $result.qq_sync_truthfulness_ok -or
    -not $result.frontend_error_logging_ok -or
    -not $result.collection_management_menu_ok -or
    -not $result.meme_membership_menu_ok -or
    -not $result.collection_drop_routing_ok -or
    -not $result.collection_sort_mode_ok -or
    -not $result.collection_sort_filter_exit_ok -or
    -not $result.collection_move_source_fixed_ok -or
    -not $result.collection_context_escape_ok -or
    -not $result.hidden_collection_settings_ok -or
    -not $result.external_import_intent_ok -or
    -not $result.hidden_collection_show_refresh_ok -or
    -not $result.system_collection_sort_ok -or
    -not $result.live_reorder_ok -or
    -not $result.sort_activation_guard_ok -or
    -not $result.immutable_card_drag_session_ok -or
    -not $result.sort_external_send_blocked_ok -or
    -not $result.unified_whole_card_route_ok -or
    -not $result.native_html_drag_disabled_ok -or
    -not $result.pointer_drag_cleanup_ok -or
    -not $result.route_drag_preview_ok -or
    -not $result.native_ole_drag_image_ok -or
    -not $result.external_file_drop_navigation_blocked_ok -or
    $result.unknown_main_api_calls.Count -ne 0 -or
    $result.missing_native_feature_calls.Count -ne 0 -or
    $result.unknown_settings_api_calls.Count -ne 0 -or
    -not $result.icon_ico_match -or
    -not $result.icon_png_match
if ($failed) {
    exit 1
}
