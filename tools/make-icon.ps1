# res\app.ico を生成する（アイコンのデザインを変えたいときだけ実行）
#   pwsh tools\make-icon.ps1
Add-Type -AssemblyName System.Drawing

function New-IconPng([int]$size) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
    $g.Clear([System.Drawing.Color]::Transparent)
    $s = $size / 256.0

    # 角丸グラデーションの下地
    $inset = 10 * $s
    $rect = New-Object System.Drawing.RectangleF($inset, $inset, ($size - 2 * $inset), ($size - 2 * $inset))
    $d = 2 * 60 * $s
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $path.AddArc($rect.X, $rect.Y, $d, $d, 180, 90)
    $path.AddArc($rect.Right - $d, $rect.Y, $d, $d, 270, 90)
    $path.AddArc($rect.Right - $d, $rect.Bottom - $d, $d, $d, 0, 90)
    $path.AddArc($rect.X, $rect.Bottom - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    $c1 = [System.Drawing.Color]::FromArgb(255, 0x8B, 0x5C, 0xF6)
    $c2 = [System.Drawing.Color]::FromArgb(255, 0x22, 0xD3, 0xEE)
    $brush = New-Object System.Drawing.Drawing2D.LinearGradientBrush($rect, $c1, $c2, 45.0)
    $g.FillPath($brush, $path)

    $white = [System.Drawing.Color]::White
    # ファインダーの四隅（小さいサイズでは省略）
    if ($size -ge 32) {
        $pen = New-Object System.Drawing.Pen($white, [float](15 * $s))
        $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
        $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
        $pen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round
        $a = 56 * $s; $b = 200 * $s; $len = 34 * $s
        foreach ($c in @(@($a, $a, 1, 1), @($b, $a, -1, 1), @($a, $b, 1, -1), @($b, $b, -1, -1))) {
            $pts = [System.Drawing.PointF[]]@(
                (New-Object System.Drawing.PointF([float]($c[0] + $c[2] * $len), [float]$c[1])),
                (New-Object System.Drawing.PointF([float]$c[0], [float]$c[1])),
                (New-Object System.Drawing.PointF([float]$c[0], [float]($c[1] + $c[3] * $len)))
            )
            $g.DrawLines($pen, $pts)
        }
        $pen.Dispose()
    }

    # 中央の「A」
    $em = if ($size -ge 32) { 118 * $s } else { 170 * $s }
    $font = New-Object System.Drawing.Font('Segoe UI', [float]$em, [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)
    $fmt = New-Object System.Drawing.StringFormat
    $fmt.Alignment = [System.Drawing.StringAlignment]::Center
    $fmt.LineAlignment = [System.Drawing.StringAlignment]::Center
    $tb = New-Object System.Drawing.SolidBrush($white)
    $g.DrawString('A', $font, $tb, (New-Object System.Drawing.RectangleF(0, [float](4 * $s), $size, $size)), $fmt)

    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    return , $ms.ToArray()
}

$sizes = 16, 20, 24, 32, 48, 64, 256
$images = foreach ($sz in $sizes) { , (New-IconPng $sz) }

$out = Join-Path (Split-Path $PSScriptRoot -Parent) 'res\app.ico'
$fs = [System.IO.File]::Create($out)
$bw = New-Object System.IO.BinaryWriter($fs)
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $dim = if ($sizes[$i] -ge 256) { 0 } else { $sizes[$i] }
    $bw.Write([byte]$dim); $bw.Write([byte]$dim); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32)
    $bw.Write([uint32]$images[$i].Length); $bw.Write([uint32]$offset)
    $offset += $images[$i].Length
}
foreach ($img in $images) { $bw.Write($img) }
$bw.Dispose(); $fs.Dispose()
"wrote $out ($((Get-Item $out).Length) bytes)"
