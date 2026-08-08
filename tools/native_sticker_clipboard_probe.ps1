param(
    [ValidateRange(0, 300)]
    [int]$WaitForChangeSeconds = 0
)

$ErrorActionPreference = "Stop"

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Security.Cryptography;
using System.Text;

public sealed class ClipboardFormatMetadata
{
    public int Id { get; set; }
    public string Name { get; set; }
    public int Tymed { get; set; }
    public string TymedName { get; set; }
    public long Size { get; set; }
    public string Sha256 { get; set; }
    public string Error { get; set; }
}

public static class NativeStickerClipboardProbe
{
    private const int MaxHashBytes = 64 * 1024 * 1024;

    [DllImport("ole32.dll")]
    private static extern int OleInitialize(IntPtr reserved);

    [DllImport("ole32.dll")]
    private static extern void OleUninitialize();

    [DllImport("ole32.dll")]
    private static extern int OleGetClipboard(out IDataObject dataObject);

    [DllImport("ole32.dll")]
    private static extern void ReleaseStgMedium(ref STGMEDIUM medium);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClipboardFormatName(
        int format, StringBuilder name, int capacity);

    [DllImport("kernel32.dll")]
    private static extern UIntPtr GlobalSize(IntPtr memory);

    [DllImport("kernel32.dll")]
    private static extern IntPtr GlobalLock(IntPtr memory);

    [DllImport("kernel32.dll")]
    private static extern bool GlobalUnlock(IntPtr memory);

    public static ClipboardFormatMetadata[] Capture()
    {
        var initialized = OleInitialize(IntPtr.Zero);
        if (initialized < 0)
            Marshal.ThrowExceptionForHR(initialized);

        try
        {
            IDataObject dataObject;
            var result = OleGetClipboard(out dataObject);
            if (result < 0)
                Marshal.ThrowExceptionForHR(result);

            var formats = new List<ClipboardFormatMetadata>();
            var enumerator = dataObject.EnumFormatEtc(DATADIR.DATADIR_GET);
            var current = new FORMATETC[1];
            var fetched = new int[1];
            while (enumerator.Next(1, current, fetched) == 0 && fetched[0] == 1)
            {
                var format = current[0];
                var metadata = new ClipboardFormatMetadata
                {
                    Id = (ushort)format.cfFormat,
                    Name = FormatName((ushort)format.cfFormat),
                    Tymed = (int)format.tymed,
                    TymedName = format.tymed.ToString(),
                    Size = -1,
                    Sha256 = ""
                };
                CaptureHGlobal(dataObject, format, metadata);
                formats.Add(metadata);
            }
            return formats.ToArray();
        }
        finally
        {
            OleUninitialize();
        }
    }

    private static void CaptureHGlobal(
        IDataObject dataObject, FORMATETC format,
        ClipboardFormatMetadata metadata)
    {
        if ((format.tymed & TYMED.TYMED_HGLOBAL) == 0)
            return;

        STGMEDIUM medium = new STGMEDIUM();
        try
        {
            dataObject.GetData(ref format, out medium);
            if (medium.tymed != TYMED.TYMED_HGLOBAL ||
                medium.unionmember == IntPtr.Zero)
                return;

            var size = checked((long)GlobalSize(medium.unionmember).ToUInt64());
            metadata.Size = size;
            if (size < 0 || size > MaxHashBytes)
            {
                metadata.Error = "hash_size_limit";
                return;
            }

            var pointer = GlobalLock(medium.unionmember);
            if (pointer == IntPtr.Zero && size != 0)
            {
                metadata.Error = "global_lock_failed";
                return;
            }
            try
            {
                var bytes = new byte[size];
                if (size != 0)
                    Marshal.Copy(pointer, bytes, 0, bytes.Length);
                using (var sha = SHA256.Create())
                    metadata.Sha256 = Hex(sha.ComputeHash(bytes));
            }
            finally
            {
                if (pointer != IntPtr.Zero)
                    GlobalUnlock(medium.unionmember);
            }
        }
        catch (Exception exception)
        {
            metadata.Error = exception.GetType().Name;
        }
        finally
        {
            if (medium.unionmember != IntPtr.Zero)
                ReleaseStgMedium(ref medium);
        }
    }

    private static string FormatName(int format)
    {
        switch (format)
        {
            case 1: return "CF_TEXT";
            case 2: return "CF_BITMAP";
            case 3: return "CF_METAFILEPICT";
            case 7: return "CF_OEMTEXT";
            case 8: return "CF_DIB";
            case 13: return "CF_UNICODETEXT";
            case 14: return "CF_ENHMETAFILE";
            case 15: return "CF_HDROP";
            case 16: return "CF_LOCALE";
            case 17: return "CF_DIBV5";
        }
        var name = new StringBuilder(256);
        return GetClipboardFormatName(format, name, name.Capacity) > 0
            ? name.ToString()
            : "FORMAT_" + format;
    }

    private static string Hex(byte[] bytes)
    {
        var value = new StringBuilder(bytes.Length * 2);
        foreach (var item in bytes)
            value.Append(item.ToString("x2"));
        return value.ToString();
    }
}
'@

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class ClipboardSequence
{
    [DllImport("user32.dll")]
    public static extern uint GetClipboardSequenceNumber();
}
'@

$initialSequence = [ClipboardSequence]::GetClipboardSequenceNumber()
if ($WaitForChangeSeconds -gt 0) {
    $deadline = [DateTime]::UtcNow.AddSeconds($WaitForChangeSeconds)
    while ([DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Milliseconds 100
        if ([ClipboardSequence]::GetClipboardSequenceNumber() -ne $initialSequence) {
            Start-Sleep -Milliseconds 150
            break
        }
    }
}

[pscustomobject]@{
    captured_at = [DateTimeOffset]::Now.ToString("o")
    initial_sequence = $initialSequence
    final_sequence = [ClipboardSequence]::GetClipboardSequenceNumber()
    formats = [NativeStickerClipboardProbe]::Capture()
} | ConvertTo-Json -Depth 5
