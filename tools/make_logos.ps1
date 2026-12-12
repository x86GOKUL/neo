# Renders the BRUTE//BEAT, BRUTE//SYS and BRUTE//LLM logos to PNG and .ico files.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_logos.ps1
#
# Both logos are drawn on a 64x64 design grid, the same geometry the apps use
# to draw them in their headers (drawLogo in apps/*/app.cpp): a colored tile
# with a thick black border and a hard black shadow, plus a symbol.
#   BEAT: yellow tile, three equalizer bars (red, pink, blue)
#   SYS:  green tile, a screen with a pulse line on a stand
#   LLM:  pink tile, a speech bubble with three dots (a reply being written)
# Output: apps/<app>/<app>.ico and docs/logo-<app>.png (512 px) for each app

param([string]$Root = (Split-Path -Parent $PSScriptRoot))

Add-Type -AssemblyName System.Drawing

function New-Color([int]$rgb) { [System.Drawing.Color]::FromArgb(255, ($rgb -shr 16) -band 255, ($rgb -shr 8) -band 255, $rgb -band 255) }
$Black = New-Color 0x000000

# Draws a filled rectangle given in grid units, snapped to whole pixels.
function Fill-Rect($g, [double]$s, [double]$x, [double]$y, [double]$w, [double]$h, $color) {
    # Floor(v + 0.5), not Round: Round sends .5 to the even number, which makes bars uneven.
    $x0 = [math]::Floor($x * $s + 0.5); $y0 = [math]::Floor($y * $s + 0.5)
    $x1 = [math]::Floor(($x + $w) * $s + 0.5); $y1 = [math]::Floor(($y + $h) * $s + 0.5)
    $b = New-Object System.Drawing.SolidBrush $color
    $g.FillRectangle($b, [int]$x0, [int]$y0, [int]($x1 - $x0), [int]($y1 - $y0))
    $b.Dispose()
}

# The neo block: hard shadow, black border, colored face. Border is in grid units.
function Draw-Block($g, [double]$s, [double]$x, [double]$y, [double]$w, [double]$h, $fill, [double]$border, [double]$shadow) {
    if ($shadow -gt 0) { Fill-Rect $g $s ($x + $shadow) ($y + $shadow) $w $h $Black }
    Fill-Rect $g $s $x $y $w $h $Black
    $bw = [math]::Max(1.0 / $s, $border)  # at least one pixel
    Fill-Rect $g $s ($x + $bw) ($y + $bw) ($w - 2 * $bw) ($h - 2 * $bw) $fill
}

function Draw-Beat($g, [double]$s) {
    Draw-Block $g $s 2 2 54 54 (New-Color 0xFFD23F) 4 6
    # Equalizer bars, bottom-aligned. Up to 24 px they are solid black: colored
    # insets that small turn into noise.
    $solid = $s * 64 -le 24
    $bars = @(@(10, 31, 17, 0xFF5C5C), @(24, 13, 35, 0xFF6B9D), @(38, 22, 26, 0x74B9FF))
    foreach ($b in $bars) {
        if ($solid) { Fill-Rect $g $s $b[0] $b[1] 10 $b[2] $Black }
        else { Draw-Block $g $s $b[0] $b[1] 10 $b[2] (New-Color $b[3]) 3 0 }
    }
}

function Draw-Sys($g, [double]$s) {
    Draw-Block $g $s 2 2 54 54 (New-Color 0x7BE495) 4 6
    # Screen.
    Draw-Block $g $s 9 10 40 29 (New-Color 0xFFFFFF) 3 0
    # Stand and base.
    Fill-Rect $g $s 25 39 8 5 $Black
    Fill-Rect $g $s 16 44 26 5 $Black
    # Pulse line inside the screen.
    $pen = New-Object System.Drawing.Pen $Black, ([float](4 * $s))
    $pen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Miter
    $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Flat
    $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Flat
    $pts = @(@(14, 26), @(20, 26), @(24, 17), @(30, 33), @(35, 20), @(38, 26), @(44, 26)) |
        ForEach-Object { New-Object System.Drawing.PointF ([float]($_[0] * $s)), ([float]($_[1] * $s)) }
    $g.DrawLines($pen, [System.Drawing.PointF[]]$pts)
    $pen.Dispose()
}

function Draw-Llm($g, [double]$s) {
    Draw-Block $g $s 2 2 54 54 (New-Color 0xFF6FA8) 4 6
    # Bubble with a stepped tail at the bottom left.
    Draw-Block $g $s 9 11 40 26 (New-Color 0xFFFFFF) 3 0
    Fill-Rect $g $s 13 37 9 4 $Black
    Fill-Rect $g $s 13 41 5 4 $Black
    # Three dots.
    foreach ($x in 16, 26, 36) { Fill-Rect $g $s $x 21 6 6 $Black }
}

function Render-Png($drawFn, [int]$size) {
    $bmp = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.Clear([System.Drawing.Color]::Transparent)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    & $drawFn $g ($size / 64.0)
    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    return , $ms.ToArray()
}

# An .ico file holding PNG images (supported since Windows Vista).
function Write-Ico($drawFn, [string]$path) {
    $sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
    $images = foreach ($sz in $sizes) { , (Render-Png $drawFn $sz) }
    $fs = [System.IO.File]::Create($path)
    $w = New-Object System.IO.BinaryWriter $fs
    $w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $sz = $sizes[$i]; $len = $images[$i].Length
        $dim = if ($sz -ge 256) { 0 } else { $sz }
        $w.Write([byte]$dim); $w.Write([byte]$dim); $w.Write([byte]0); $w.Write([byte]0)
        $w.Write([uint16]1); $w.Write([uint16]32); $w.Write([uint32]$len); $w.Write([uint32]$offset)
        $offset += $len
    }
    foreach ($img in $images) { $w.Write($img) }
    $w.Close()
}

$logos = @(
    @{ Draw = ${function:Draw-Beat}; Ico = "apps\brute_beat\brute_beat.ico"; Png = "docs\logo-brute-beat.png" },
    @{ Draw = ${function:Draw-Sys};  Ico = "apps\brute_sys\brute_sys.ico";   Png = "docs\logo-brute-sys.png" },
    @{ Draw = ${function:Draw-Llm};  Ico = "apps\brute_llm\brute_llm.ico";   Png = "docs\logo-brute-llm.png" }
)
foreach ($l in $logos) {
    Write-Ico $l.Draw (Join-Path $Root $l.Ico)
    [System.IO.File]::WriteAllBytes((Join-Path $Root $l.Png), (Render-Png $l.Draw 512))
    "wrote $($l.Ico) and $($l.Png)"
}
