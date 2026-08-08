param(
    [string]$LogPath = (Join-Path $env:TEMP 'ohmm-ole-drag-probe.jsonl')
)

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

function Write-ProbeEvent {
    param([object]$Value)
    $Value | ConvertTo-Json -Compress | Add-Content -LiteralPath $LogPath -Encoding UTF8
}

$form = New-Object System.Windows.Forms.Form
$form.Text = 'OhMyMeme OLE Drag Probe'
$form.Width = 720
$form.Height = 360
$form.AllowDrop = $true
$label = New-Object System.Windows.Forms.Label
$label.Dock = 'Fill'
$label.TextAlign = 'MiddleCenter'
$label.Font = New-Object System.Drawing.Font('Segoe UI', 14)
$label.Text = "Drag a QQ or WeChat sticker here.`r`nOnly format names, types, sizes, and hashes are recorded."
$form.Controls.Add($label)

$form.Add_DragEnter({
    param($sender, $event)
    $event.Effect = [System.Windows.Forms.DragDropEffects]::Copy
})

$form.Add_DragDrop({
    param($sender, $event)
    $records = @()
    foreach ($format in $event.Data.GetFormats($true)) {
        $record = [ordered]@{format = $format; type = $null; size = $null; sha256 = $null; extensions = $null}
        try {
            $value = $event.Data.GetData($format, $true)
            if ($value -is [string[]]) {
                $record.type = 'file-list'
                $record.size = $value.Count
                $record.extensions = @($value | ForEach-Object {
                    [System.IO.Path]::GetExtension($_).ToLowerInvariant()
                } | Where-Object { $_ })
            } elseif ($value -is [System.IO.Stream]) {
                $record.type = $value.GetType().FullName
                $memory = New-Object System.IO.MemoryStream
                $value.CopyTo($memory)
                $bytes = $memory.ToArray()
                $record.size = $bytes.Length
                $record.sha256 = ([BitConverter]::ToString(
                    [Security.Cryptography.SHA256]::Create().ComputeHash($bytes))).Replace('-', '').ToLowerInvariant()
            } elseif ($value -is [byte[]]) {
                $record.type = 'byte[]'
                $record.size = $value.Length
                $record.sha256 = ([BitConverter]::ToString(
                    [Security.Cryptography.SHA256]::Create().ComputeHash($value))).Replace('-', '').ToLowerInvariant()
            } elseif ($null -eq $value) {
                $record.type = 'null'
            } else {
                $record.type = $value.GetType().FullName
                $record.size = $value.ToString().Length
            }
        } catch {
            $record.type = 'error'
        }
        $records += [pscustomobject]$record
    }
    Write-ProbeEvent ([ordered]@{captured_at = (Get-Date).ToString('o'); formats = $records})
    $label.Text = "Captured $($records.Count) formats.`r`nLog: $LogPath`r`nYou can drag another item."
})

Write-ProbeEvent ([ordered]@{started_at = (Get-Date).ToString('o'); pid = $PID})
[System.Windows.Forms.Application]::Run($form)
