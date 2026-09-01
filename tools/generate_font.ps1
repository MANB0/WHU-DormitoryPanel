param(
    [string]$FontPath = "C:\Windows\Fonts\Noto Sans SC (TrueType).otf"
)

$ErrorActionPreference = "Stop"
$projectRoot = Split-Path -Parent $PSScriptRoot
$sourcePath = Join-Path $projectRoot "src\main.cpp"
$outputPath = Join-Path $projectRoot "src\ui_font_cn_16.c"

# Unicode code points reserved for the planned electricity page. Keeping this
# script ASCII-only avoids Windows PowerShell 5 interpreting UTF-8 as ANSI.
$futureCodePoints = @(
    0x4F59, 0x5143, 0x5237, 0x5269, 0x533A, 0x5355, 0x5386, 0x53D6,
    0x53F2, 0x57DF, 0x5C42, 0x5E74, 0x5EA6, 0x5EFA, 0x623F, 0x6284,
    0x65B0, 0x65E5, 0x6628, 0x66F4, 0x6700, 0x6708, 0x697C, 0x6B20,
    0x7528, 0x7535, 0x7B51, 0x83B7, 0x8868, 0x8D39, 0x8FD1, 0x91CF,
    0x95F4,
    # Current area/building names returned by the official WHU student-room
    # cascade. Keep these even when a name is not present in main.cpp.
    0x4E5D, 0x4FE1, 0x516C, 0x533A, 0x533B, 0x53F7, 0x56ED, 0x56FD,
    0x5B66, 0x5BBF, 0x5BD3, 0x5C71, 0x5DE5, 0x5E74, 0x606F, 0x6559,
    0x6587, 0x65B0, 0x660E, 0x67AB, 0x680B, 0x6842, 0x6885, 0x697C,
    0x6E56, 0x6EE8, 0x73C8, 0x73DE, 0x73E0, 0x7406, 0x751F, 0x7EE7,
    0x7EED, 0x80B2, 0x820D, 0x897F, 0x90E8, 0x9644, 0x9645, 0x9662,
    0x9752, 0xFF08, 0xFF09,
    # Some room entries are named facilities rather than numbers (for
    # example the platform currently returns "laundry room" on floor 3).
    0x6D17, 0x8863, 0x673A, 0x6D3B, 0x52A8, 0x5BA4, 0x503C, 0x73ED,
    0x4E1C, 0x5357, 0x5317, 0x5DE6, 0x53F3
)
$source = Get-Content -LiteralPath $sourcePath -Raw -Encoding UTF8
$sourceCodePoints = $source.ToCharArray() |
    Where-Object { [int]$_ -gt 127 } |
    ForEach-Object { [int]$_ }
$codePoints = @($sourceCodePoints) + $futureCodePoints |
    Sort-Object -Unique |
    ForEach-Object { "0x{0:X4}" -f $_ }
$range = "0x20-0x7E," + ($codePoints -join ",")

& npx.cmd --yes lv_font_conv@1.5.3 `
    --size 16 `
    --bpp 4 `
    --format lvgl `
    --font $FontPath `
    --range $range `
    --no-compress `
    --no-kerning `
    --lv-include lvgl.h `
    --lv-font-name ui_font_cn_16 `
    --output $outputPath

if ($LASTEXITCODE -ne 0) {
    throw "lv_font_conv failed with exit code $LASTEXITCODE"
}

Write-Host "Generated $outputPath with $($codePoints.Count) non-ASCII glyphs."
