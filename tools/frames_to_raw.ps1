param(
    [Parameter(Mandatory = $true)][string]$FrameDir,
    [Parameter(Mandatory = $true)][string]$OutFile,
    [int]$Step = 5,
    [int]$Width = 480,
    [int]$Height = 270
)

Add-Type -AssemblyName System.Drawing

$files = @(Get-ChildItem -Path $FrameDir -Filter 'frame-*.jpg' | Sort-Object Name)
if ($files.Count -eq 0) {
    Write-Error "no frames found in $FrameDir"
    exit 2
}
if (($Width % 4) -ne 0) {
    Write-Error "Width must be a multiple of 4"
    exit 2
}

$fs = [System.IO.File]::Open($OutFile, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write)
$bmp = New-Object System.Drawing.Bitmap($Width, $Height, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBilinear
$g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
$g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
$rect = New-Object System.Drawing.Rectangle(0, 0, $Width, $Height)
$written = 0

try {
    for ($i = 0; $i -lt $files.Count; $i += $Step) {
        $img = [System.Drawing.Image]::FromFile($files[$i].FullName)
        try {
            $g.DrawImage($img, 0, 0, $Width, $Height)
            $data = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
            try {
                $len = $data.Stride * $Height
                $buf = New-Object byte[] $len
                [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $buf, 0, $len)
                $fs.Write($buf, 0, $len)
                $written++
            } finally {
                $bmp.UnlockBits($data)
            }
        } finally {
            $img.Dispose()
        }
    }
} finally {
    $g.Dispose()
    $bmp.Dispose()
    $fs.Close()
}

Write-Output $written
