# Draws the application icon (equalizer bars on a gradient tile) into ui\app.ico.
Add-Type -AssemblyName System.Drawing
$target = Join-Path (Split-Path $PSScriptRoot -Parent) 'ui\app.ico'

function New-Tile([int]$size) {
    $bmp = New-Object Drawing.Bitmap $size, $size
    $g = [Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $s = $size / 256.0
    function Rounded($x, $y, $w, $h, $r) {
        $p = New-Object Drawing.Drawing2D.GraphicsPath
        $d = 2 * $r
        $p.AddArc($x, $y, $d, $d, 180, 90); $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
        $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90); $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
        $p.CloseFigure(); $p
    }
    $rect = New-Object Drawing.RectangleF 0, 0, $size, $size
    $fill = New-Object Drawing.Drawing2D.LinearGradientBrush $rect, ([Drawing.Color]::FromArgb(76, 157, 255)), ([Drawing.Color]::FromArgb(139, 92, 246)), 45.0
    $g.FillPath($fill, (Rounded (8 * $s) (8 * $s) (240 * $s) (240 * $s) (56 * $s)))
    $white = [Drawing.Brushes]::White
    # three faders: track and knob
    $x = 70, 128, 186; $knob = 160, 88, 128
    $track = New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(120, 255, 255, 255))
    for ($i = 0; $i -lt 3; $i++) {
        $g.FillPath($track, (Rounded (($x[$i] - 8) * $s) (52 * $s) (16 * $s) (152 * $s) (8 * $s)))
        $g.FillPath($white, (Rounded (($x[$i] - 23) * $s) (($knob[$i] - 17) * $s) (46 * $s) (34 * $s) (12 * $s)))
    }
    $g.Dispose()
    $ms = New-Object IO.MemoryStream
    $bmp.Save($ms, [Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    , $ms.ToArray()
}

$sizes = 16, 20, 24, 32, 48, 64, 128, 256
$images = @(foreach ($n in $sizes) { , (New-Tile $n) })
$out = New-Object IO.MemoryStream
$w = New-Object IO.BinaryWriter $out
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $dim = [byte]($sizes[$i] % 256)
    $w.Write($dim); $w.Write($dim); $w.Write([byte]0); $w.Write([byte]0)
    $w.Write([uint16]1); $w.Write([uint16]32); $w.Write([uint32]$images[$i].Length); $w.Write([uint32]$offset)
    $offset += $images[$i].Length
}
foreach ($img in $images) { $w.Write([byte[]]$img) }
[IO.File]::WriteAllBytes($target, $out.ToArray())
Write-Host "Written $target"
