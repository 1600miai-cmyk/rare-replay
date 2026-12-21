# Draws src/RareReplay.ico: the Rare black tile with a replay arrow around a play triangle.
param([string]$Root = $PSScriptRoot)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$design = Join-Path $Root 'design'
New-Item -ItemType Directory -Force -Path $design | Out-Null

function New-RoundedPath($x, $y, $width, $height, $radius) {
    $diameter = 2 * $radius
    $path = [Drawing.Drawing2D.GraphicsPath]::new()
    $path.AddArc($x, $y, $diameter, $diameter, 180, 90)
    $path.AddArc($x + $width - $diameter, $y, $diameter, $diameter, 270, 90)
    $path.AddArc($x + $width - $diameter, $y + $height - $diameter, $diameter, $diameter, 0, 90)
    $path.AddArc($x, $y + $height - $diameter, $diameter, $diameter, 90, 90)
    $path.CloseFigure()
    $path
}

function New-IconBytes([int]$Size) {
    $bmp = [Drawing.Bitmap]::new($Size, $Size, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($bmp)
    $background = [Drawing.SolidBrush]::new([Drawing.Color]::FromArgb(9, 9, 9))
    $outline = [Drawing.Pen]::new([Drawing.Color]::FromArgb(42, 42, 42), 4)
    $frame = New-RoundedPath 5 5 246 246 50
    $ring = [Drawing.Pen]::new([Drawing.Color]::FromArgb(249, 249, 249), 20)
    $ring.StartCap = [Drawing.Drawing2D.LineCap]::Round
    $arrowInk = [Drawing.SolidBrush]::new([Drawing.Color]::FromArgb(249, 249, 249))
    $playInk = [Drawing.SolidBrush]::new([Drawing.Color]::FromArgb(160, 160, 160))
    $bytes = [IO.MemoryStream]::new()
    try {
        $g.Clear([Drawing.Color]::Transparent)
        $g.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $g.ScaleTransform($Size / 256.0, $Size / 256.0)
        $g.FillPath($background, $frame)
        $g.DrawPath($outline, $frame)

        # Ring turning counterclockwise (replay): open at the top left, arrowhead at the top right end.
        $cx = 128; $cy = 132; $r = 70
        $g.DrawArc($ring, $cx - $r, $cy - $r, 2 * $r, 2 * $r, 290, 290)
        $tip = [Drawing.PointF[]]@(
            [Drawing.PointF]::new(162, 52),
            [Drawing.PointF]::new(114, 50),
            [Drawing.PointF]::new(144, 90)
        )
        $g.FillPolygon($arrowInk, $tip)

        $play = [Drawing.PointF[]]@(
            [Drawing.PointF]::new(112, 104),
            [Drawing.PointF]::new(160, 132),
            [Drawing.PointF]::new(112, 160)
        )
        $g.FillPolygon($playInk, $play)

        $bmp.Save($bytes, [Drawing.Imaging.ImageFormat]::Png)
        return ,$bytes.ToArray()
    }
    finally {
        $bytes.Dispose(); $playInk.Dispose(); $arrowInk.Dispose(); $ring.Dispose()
        $frame.Dispose(); $outline.Dispose(); $background.Dispose(); $g.Dispose(); $bmp.Dispose()
    }
}

$sizes = @(16, 24, 32, 48, 64, 128, 256)
$layers = @{}
foreach ($size in $sizes) { $layers[$size] = New-IconBytes $size }
[IO.File]::WriteAllBytes((Join-Path $design 'rare-replay.png'), $layers[256])
New-Item -ItemType Directory -Force -Path (Join-Path $Root 'src') | Out-Null
$writer = [IO.BinaryWriter]::new([IO.File]::Create((Join-Path $Root 'src/RareReplay.ico')))
try {
    foreach ($value in 0, 1, $sizes.Count) { $writer.Write([uint16]$value) }
    $offset = 6 + 16 * $sizes.Count
    foreach ($size in $sizes) {
        $edge = if ($size -eq 256) { 0 } else { $size }
        foreach ($value in $edge, $edge, 0, 0) { $writer.Write([byte]$value) }
        $writer.Write([uint16]1)
        $writer.Write([uint16]32)
        $writer.Write([uint32]$layers[$size].Length)
        $writer.Write([uint32]$offset)
        $offset += $layers[$size].Length
    }
    foreach ($size in $sizes) { $writer.Write([byte[]]$layers[$size]) }
}
finally { $writer.Dispose() }
