# Renders the Opal logo (assets/opal.png + multi-size assets/opal.ico) with GDI+.
# Usage: powershell -ExecutionPolicy Bypass -File assets/make-logo.ps1
Add-Type -AssemblyName System.Drawing
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

function New-Squircle([float]$cx, [float]$cy, [float]$r, [float]$n) {
    # superellipse |x|^n + |y|^n = r^n : softer than a rounded rect, like a polished stone
    $pts = New-Object 'System.Drawing.PointF[]' 360
    for ($i = 0; $i -lt 360; $i++) {
        $t = $i * [Math]::PI / 180
        $c = [Math]::Cos($t); $s = [Math]::Sin($t)
        $x = [Math]::Sign($c) * [Math]::Pow([Math]::Abs($c), 2 / $n) * $r
        $y = [Math]::Sign($s) * [Math]::Pow([Math]::Abs($s), 2 / $n) * $r
        $pts[$i] = New-Object System.Drawing.PointF ([float]($cx + $x)), ([float]($cy + $y))
    }
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $p.AddPolygon($pts)
    return $p
}

function New-Note([float]$k, [float]$dx, [float]$dy) {
    # eighth note, designed on a 512 grid
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $m = New-Object System.Drawing.Drawing2D.Matrix
    $m.RotateAt(-22, (New-Object System.Drawing.PointF (218 * $k + $dx), (352 * $k + $dy)))
    $head = New-Object System.Drawing.Drawing2D.GraphicsPath
    $head.AddEllipse([float](154 * $k + $dx), [float](306 * $k + $dy), [float](128 * $k), [float](92 * $k))
    $head.Transform($m)
    $p.AddPath($head, $false)
    $p.AddRectangle((New-Object System.Drawing.RectangleF ([float](258 * $k + $dx)), ([float](128 * $k + $dy)), ([float](30 * $k)), ([float](222 * $k))))
    $flag = New-Object System.Drawing.Drawing2D.GraphicsPath
    $flag.AddBezier((258 * $k + $dx), (128 * $k + $dy), (300 * $k + $dx), (150 * $k + $dy), (392 * $k + $dx), (170 * $k + $dy), (372 * $k + $dx), (282 * $k + $dy))
    $flag.AddBezier((372 * $k + $dx), (282 * $k + $dy), (356 * $k + $dx), (224 * $k + $dy), (320 * $k + $dx), (206 * $k + $dy), (288 * $k + $dx), (200 * $k + $dy))
    $flag.AddLine((288 * $k + $dx), (200 * $k + $dy), (258 * $k + $dx), (190 * $k + $dy))
    $flag.CloseFigure()
    $p.AddPath($flag, $false)
    $p.FillMode = [System.Drawing.Drawing2D.FillMode]::Winding
    return $p
}

function Render([int]$size) {
    $S = 512
    $bmp = New-Object System.Drawing.Bitmap $S, $S, ([System.Drawing.Imaging.PixelFormat]::Format32bppPArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'; $g.PixelOffsetMode = 'HighQuality'; $g.CompositingQuality = 'HighQuality'
    $g.Clear([System.Drawing.Color]::Transparent)

    $body = New-Squircle 256 256 226 4.2

    # soft drop shadow (stacked, growing, faint)
    for ($i = 12; $i -ge 1; $i--) {
        $sh = New-Squircle 256 (262 + $i) (226 + $i * 0.8) 4.2
        $b = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb([int](6 + (12 - $i) * 0.6), 20, 10, 40))
        $g.FillPath($b, $sh); $b.Dispose(); $sh.Dispose()
    }

    # iridescent base: sky blue -> violet -> orchid -> pink
    $lg = New-Object System.Drawing.Drawing2D.LinearGradientBrush ((New-Object System.Drawing.PointF 40, 40), (New-Object System.Drawing.PointF 480, 480), [System.Drawing.Color]::Black, [System.Drawing.Color]::White)
    $blend = New-Object System.Drawing.Drawing2D.ColorBlend 4
    $blend.Colors = @([System.Drawing.Color]::FromArgb(255, 92, 170, 255), [System.Drawing.Color]::FromArgb(255, 132, 104, 255),
                      [System.Drawing.Color]::FromArgb(255, 214, 106, 226), [System.Drawing.Color]::FromArgb(255, 255, 150, 176))
    $blend.Positions = @(0.0, 0.42, 0.78, 1.0)
    $lg.InterpolationColors = $blend
    $g.FillPath($lg, $body)

    $g.SetClip($body)
    # opal fire: cool mint glow bottom-left, warm glow top-right
    foreach ($spot in @(@(120, 400, 210, 120, 255, 230, 120), @(400, 110, 190, 255, 220, 160, 90))) {
        $gp = New-Object System.Drawing.Drawing2D.GraphicsPath
        $gp.AddEllipse([float]($spot[0] - $spot[2]), [float]($spot[1] - $spot[2]), [float]($spot[2] * 2), [float]($spot[2] * 2))
        $pg = New-Object System.Drawing.Drawing2D.PathGradientBrush $gp
        $pg.CenterColor = [System.Drawing.Color]::FromArgb($spot[6], $spot[3], $spot[4], $spot[5])
        $pg.SurroundColors = @([System.Drawing.Color]::FromArgb(0, $spot[3], $spot[4], $spot[5]))
        $g.FillPath($pg, $gp); $pg.Dispose(); $gp.Dispose()
    }
    # glass gloss on the top half
    $gloss = New-Object System.Drawing.Drawing2D.GraphicsPath
    $gloss.AddEllipse(-80, -260, 672, 540)
    $glb = New-Object System.Drawing.Drawing2D.LinearGradientBrush ((New-Object System.Drawing.PointF 0, 20), (New-Object System.Drawing.PointF 0, 190), [System.Drawing.Color]::FromArgb(70, 255, 255, 255), [System.Drawing.Color]::FromArgb(0, 255, 255, 255))
    $g.IntersectClip((New-Object System.Drawing.RectangleF 0, 0, 512, 189))
    $g.FillPath($glb, $gloss)
    $g.SetClip($body)

    # note: soft shadow then crisp white
    for ($i = 6; $i -ge 1; $i--) {
        $ns = New-Note 1 ($i * 0.6) ($i * 1.6)
        $b = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(14, 40, 10, 80))
        $g.FillPath($b, $ns); $b.Dispose(); $ns.Dispose()
    }
    $note = New-Note 1 0 0
    $wb = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(250, 255, 255, 255))
    $g.FillPath($wb, $note)
    $g.ResetClip()

    # hairline glass edge
    $edge = New-Squircle 256 256 222 4.2
    $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(70, 255, 255, 255)), 5
    $g.DrawPath($pen, $edge)
    $g.Dispose()

    if ($size -eq $S) { return $bmp }
    $out = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g2 = [System.Drawing.Graphics]::FromImage($out)
    $g2.InterpolationMode = 'HighQualityBicubic'; $g2.PixelOffsetMode = 'HighQuality'; $g2.CompositingQuality = 'HighQuality'
    $g2.Clear([System.Drawing.Color]::Transparent)
    $g2.DrawImage($bmp, 0, 0, $size, $size)
    $g2.Dispose(); $bmp.Dispose()
    return $out
}

$master = Render 512
$master.Save((Join-Path $here 'opal.png'), [System.Drawing.Imaging.ImageFormat]::Png)
$master.Dispose()

# multi-size .ico with PNG-compressed entries (Vista+)
$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$blobs = foreach ($s in $sizes) {
    $b = Render $s
    $ms = New-Object System.IO.MemoryStream
    $b.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png); $b.Dispose()
    , $ms.ToArray()
}
$fs = [System.IO.File]::Create((Join-Path $here 'opal.ico'))
$w = New-Object System.IO.BinaryWriter $fs
$w.Write([UInt16]0); $w.Write([UInt16]1); $w.Write([UInt16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $s = $sizes[$i]; $d = $blobs[$i]
    $w.Write([byte]($(if ($s -ge 256) { 0 } else { $s }))); $w.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))
    $w.Write([byte]0); $w.Write([byte]0); $w.Write([UInt16]1); $w.Write([UInt16]32)
    $w.Write([UInt32]$d.Length); $w.Write([UInt32]$offset)
    $offset += $d.Length
}
foreach ($d in $blobs) { $w.Write($d) }
$w.Close()
"opal.png + opal.ico written"
