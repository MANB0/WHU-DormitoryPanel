# Requires PowerShell 5.1+ and Node.js. For offline regeneration, supply
# -FontPath (NotoSansSC-Regular.otf) and -ConverterPath (lv_font_conv 1.5.3).
# -ExtraCharacters also reserves text that comes from a server at runtime.
param(
    [string]$FontPath,
    [string]$ExtraCharacters = "",
    [string]$ConverterPath,
    [string]$LicensePath
)

$ErrorActionPreference = "Stop"
$src = Join-Path (Split-Path -Parent $PSScriptRoot) "src"
$output = Join-Path $src "ui_font_cn_16.c"
$utf8 = [Text.UTF8Encoding]::new($false, $true)

# Include the original UI, building/room names returned by the school, and
# usage statistics even when generating from a clean tree. Only scan UI
# sources. Never include credentials, local configuration or build files.
$reserved = @'
4F20 4F9D 5012 53CA 5E8F 6240 7167
00A5 00B0 00B7 2026 2500 25CB 25CF 3001 3002 4E00 4E03 4E0A 4E0B 4E0D 4E0E 4E1C
4E22 4E2A 4E2D 4E3A 4E3B 4E5D 4E86 4E8C 4E8E 4EC5 4ECA 4ECD 4ED6 4ED8 4EE4 4EE5
4EF6 4EF7 4EFB 4F18 4F1A 4F30 4F4E 4F59 4F7F 4F9B 4FDD 4FE1 5019 503C 505C 5141
5143 5145 5148 5165 516C 5171 5173 5176 518D 51B7 51C6 51FA 51FB 5206 5207 5217
521B 5230 5236 5237 524D 5269 529F 52A0 52A1 52A8 52BF 52FF 5317 5339 533A 533B
5355 5357 5361 5386 539F 53C2 53D1 53D6 53EA 53EF 53F0 53F2 53F3 53F7 5408 540C
540E 5411 5426 542F 548C 54CD 5668 56DE 56ED 56FA 56FD 56FE 5728 5747 5757 578B
57DF 5904 5907 590D 5916 591A 5929 5931 59CB 5B58 5B66 5B89 5B8C 5B9D 5B9E 5BA4
5BBF 5BC6 5BD3 5BDF 5BF9 5C06 5C11 5C1A 5C1D 5C31 5C42 5C71 5CF0 5DE5 5DE6 5DF2
5E73 5E74 5E76 5E94 5EA6 5EF6 5EFA 5F00 5F0F 5F53 5F55 5F85 5FAE 5FC3 5FD9 6001
603B 6062 606F 60C5 6210 6216 622A 623F 624B 626B 6284 62E9 6307 6309 6362 636E
63A5 63A7 63CF 63D0 652F 6536 653E 6548 6559 6570 6574 6587 65AD 65B0 65B9 65E0
65E5 65E7 65F6 660E 6628 662F 6682 66F4 6700 6708 6709 671F 672A 672C 673A 675F
6761 677F 67AB 67E5 6807 680B 6821 6838 6842 6848 6885 68C0 697C 6982 6A21 6B20
6B21 6B3E 6B62 6B63 6B65 6BCF 6C34 6C42 6CA1 6CD5 6D17 6D3B 6D4B 6D88 6E20 6E29
6E56 6E7F 6ED1 6EE8 70B9 70ED 7247 72B6 73B0 73C8 73DE 73E0 73ED 7406 751F 7528
7531 7533 7535 7559 767D 7684 76D1 770B 7801 786E 79BB 7A0D 7A7A 7B14 7B49 7B51
7B97 7CFB 7D2F 7EA2 7EA6 7EBF 7EC6 7ED3 7EDC 7EDF 7EE7 7EEA 7EED 7EF4 7F13 7F34
7F3A 7F51 7F6E 7F8E 8003 800C 8054 80B2 80FD 81EA 81F3 820D 83B7 884C 8863 8868
897F 8981 89C2 89C8 8BA1 8BA2 8BA4 8BAE 8BB0 8BB8 8BBE 8BD5 8BDD 8BE2 8BE6 8BF7
8BFB 8C03 8D25 8D26 8D39 8D77 8D85 8D8B 8DB3 8DEF 8F7D 8F93 8FC7 8FD1 8FD4 8FD8
8FD9 8FDB 8FDE 8FDF 9000 9001 9009 9010 9053 9065 907F 90E8 914D 9192 91CD 91CF
91D1 95ED 95F4 9644 9645 9662 9664 9700 9752 9760 9762 9875 9879 9884 989D 98CE
9A8C FF08 FF09 FF0C FF1A FF1B
'@

function Get-GlyphTable([string]$Text) {
    # Each uncompressed 4bpp bitmap is followed by zero or one padding nibble.
    # Keep stored pixels and metrics when extending the checked-in font, since
    # different builds of the same typeface rasterize slightly differently.
    $blocks = [regex]::Matches($Text, '(?m)^    /\* U\+([0-9A-Fa-f]+) [^\n]*\*/(?:\n    0x[0-9a-f, x]+)*')
    $metrics = [regex]::Matches($Text, '(?m)^    \{\.bitmap_index = (\d+)(, \.adv_w = \d+, \.box_w = (\d+), \.box_h = (\d+), \.ofs_x = -?\d+, \.ofs_y = -?\d+\})')
    if (!$blocks.Count -or $blocks.Count + 1 -ne $metrics.Count) {
        throw "Unexpected LVGL font layout. Use lv_font_conv 1.5.3 with uncompressed bitmaps."
    }
    $result = @{}
    $offset = 0
    for ($i = 0; $i -lt $blocks.Count; $i++) {
        $cp = [Convert]::ToInt32($blocks[$i].Groups[1].Value, 16)
        $d = $metrics[$i + 1].Groups
        $length = [int][Math]::Ceiling([int]$d[3].Value * [int]$d[4].Value / 2.0)
        $block = $blocks[$i].Value.TrimEnd(',')
        if ($offset -ne [int]$d[1].Value -or
            $length -ne [regex]::Matches($block, '0x[0-9a-f]+').Count -or
            ($cp -ne 32 -and !$length) -or $result.ContainsKey($cp)) {
            throw ("Invalid bitmap or metrics at U+{0:X4}." -f $cp)
        }
        $result[$cp] = @{ Pixels = $block; Length = $length; Metrics = $d[2].Value }
        $offset += $length
    }
    return $result
}

$previous = @{}
$old = ""
$license = ""
if (Test-Path -LiteralPath $output) {
    $old = [IO.File]::ReadAllText($output, $utf8).Replace([string][char]13, "")
    $previous = Get-GlyphTable $old
    $license = [regex]::Match($old, '(?s)/\* OFL-1.1\n(.*?)\n\*/').Groups[1].Value
}
if ($LicensePath) {
    $license = [IO.File]::ReadAllText((Resolve-Path -LiteralPath $LicensePath).Path, $utf8)
}
if (!$license) {
    # A clean rebuild without the checked-in C file also needs the notice.
    $notice = [IO.Path]::GetTempFileName()
    try {
        $licenseUrl = "https://raw.githubusercontent.com/notofonts/noto-cjk/main/Sans/LICENSE"
        Invoke-WebRequest -Uri $licenseUrl -OutFile $notice -UseBasicParsing
        if ((Get-FileHash -LiteralPath $notice -Algorithm SHA256).Hash -ne
            "6A73F9541C2DE74158C0E7CF6B0A58EF774F5A780BF191F2D7EC9CC53EFE2BF2") {
            throw "Upstream license changed. Check it and pass -LicensePath explicitly."
        }
        $license = [IO.File]::ReadAllText($notice, $utf8)
    } finally {
        Remove-Item -LiteralPath $notice -ErrorAction SilentlyContinue
    }
}
$license = $license.Replace([string][char]13, "").Trim()
if (!$license.Contains("SIL OPEN FONT LICENSE Version 1.1") -or $license.Contains("*/")) {
    throw "Invalid font license."
}

$points = [Collections.Generic.SortedSet[int]]::new()
foreach ($code in ($reserved -split '\s+')) { [void]$points.Add([Convert]::ToInt32($code, 16)) }
foreach ($code in $previous.Keys) { [void]$points.Add($code) }
foreach ($code in 32..126) { [void]$points.Add($code) }
$ui = Get-ChildItem -LiteralPath $src -File | Where-Object {
    $_.Name -eq "main.cpp" -or $_.Name -like "*_view.h"
}
$text = $ExtraCharacters
foreach ($file in $ui) { $text += [IO.File]::ReadAllText($file.FullName, $utf8) }
foreach ($match in [regex]::Matches($text, '[^\x00-\x7F]')) {
    $code = [int][char]$match.Value
    if ([char]::IsSurrogate([char]$code)) { throw "This LVGL font supports BMP text only." }
    [void]$points.Add($code)
}
$range = "0x20-0x7E," + (($points | Where-Object { $_ -gt 127 } | ForEach-Object { "0x{0:X4}" -f $_ }) -join ",")

# Pinned upstream Sans2.004 release. For offline use, supply this OTF with
# -FontPath. The generated source never contains local filenames or options.
$url = "https://raw.githubusercontent.com/notofonts/noto-cjk/Sans2.004/Sans/SubsetOTF/SC/NotoSansSC-Regular.otf"
$fontHash = "FAA6C9DF652116DDE789D351359F3D7E5D2285A2B2A1F04A2D7244DF706D5EA9"
$tmp = [IO.Path]::GetTempFileName()
$download = "$tmp.otf"
try {
    if (!$FontPath) {
        Invoke-WebRequest -Uri $url -OutFile $download -UseBasicParsing
        $FontPath = $download
    }
    $font = (Resolve-Path -LiteralPath $FontPath).Path
    if ((Get-FileHash -LiteralPath $font -Algorithm SHA256).Hash -ne $fontHash) {
        throw "Expected Noto Sans SC Regular 2.004 from $url"
    }
    $options = @("--size", "16", "--bpp", "4", "--format", "lvgl",
        "--font", $font, "--range", $range, "--no-compress", "--no-kerning",
        "--lv-include", "lvgl.h", "--lv-font-name", "ui_font_cn_16", "--output", $tmp)
    if ($ConverterPath) {
        & $ConverterPath @options
    } else {
        & npx.cmd --yes lv_font_conv@1.5.3 @options
    }
    if ($LASTEXITCODE -ne 0) { throw "lv_font_conv failed ($LASTEXITCODE)." }
    $generated = [IO.File]::ReadAllText($tmp, $utf8).Replace([string][char]13, "")
    $fresh = Get-GlyphTable $generated
    $begin = $generated.IndexOf("#ifdef LV_LVGL_H_INCLUDE_SIMPLE")
    $pixels = $generated.IndexOf("    /* U+0020 ")
    $after = $generated.IndexOf("};", $pixels)
    $metrics = $generated.IndexOf("    {.bitmap_index", $after)
    $first = $generated.IndexOf("    {.bitmap_index", $metrics + 1)
    $end = $generated.IndexOf("};", $first)
    if ($begin -lt 0 -or $fresh.Count -ne $points.Count -or
        $generated -notmatch '\.line_height = 20,' -or $generated -notmatch '\.base_line = 5,') {
        throw "Glyph coverage or vertical metrics would change unexpectedly."
    }

    $rows = [Collections.Generic.List[string]]::new()
    $desc = [Collections.Generic.List[string]]::new()
    $offset = 0
    foreach ($cp in $points) {
        if (!$fresh.ContainsKey($cp)) { throw ("Missing U+{0:X4}" -f $cp) }
        $glyph = $fresh[$cp]
        if ($previous.ContainsKey($cp)) { $glyph = $previous[$cp] }
        $row = $glyph.Pixels
        if ($glyph.Length -and $cp -ne $points.Max) { $row += "," }
        $rows.Add($row)
        $desc.Add("    {.bitmap_index = $offset" + $glyph.Metrics)
        $offset += $glyph.Length
    }
    $lf = [string][char]10
    $header = @"
/* Generated by tools/generate_font.ps1 using lv_font_conv 1.5.3.
 * Panel UI bitmap subset, 16 px, 4 bpp. Original glyphs retained.
 * Noto Sans SC Regular 2.004. Copyright 2014-2021 Adobe (http://www.adobe.com/).
 * https://github.com/notofonts/noto-cjk/tree/Sans2.004/Sans/SubsetOTF/SC
 */
/* OFL-1.1
$license
*/
"@
    $result = $header + $lf + $lf + $generated.Substring($begin, $pixels - $begin) +
        ($rows -join ($lf + $lf)) + $lf + $generated.Substring($after, $first - $after) +
        ($desc -join ("," + $lf)) + $lf + $generated.Substring($end)
    $result = $result.Replace([string][char]13, "")
    [void](Get-GlyphTable $result)
    if ($result -cne $old) { [IO.File]::WriteAllText($output, $result, $utf8) }
    Write-Host "ui_font_cn_16.c contains $($points.Count) glyphs and $offset bitmap bytes."
} finally {
    Remove-Item -LiteralPath $tmp -ErrorAction SilentlyContinue
    if (Test-Path -LiteralPath $download) { Remove-Item -LiteralPath $download }
}
