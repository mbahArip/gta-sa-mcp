param(
    [Parameter(Mandatory = $true)][string]$FrameDir,
    [Parameter(Mandatory = $true)][string]$OutFile,
    [int]$Step = 5,
    [int]$Width = 0,
    [int]$Height = 0
)

Add-Type -AssemblyName System.Drawing

$files = @(Get-ChildItem -Path $FrameDir -Filter 'frame-*.jpg' | Sort-Object Name)
if ($files.Count -eq 0) {
    Write-Error "no frames found in $FrameDir"
    exit 2
}

$fs = [System.IO.File]::Open($OutFile, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write)
$written = 0

try {
    for ($i = 0; $i -lt $files.Count; $i += $Step) {
        $img = [System.Drawing.Image]::FromFile($files[$i].FullName)
        try {
            $targetW = if ($Width -gt 0) { $Width } else { $img.Width }
            $targetH = if ($Height -gt 0) { $Height } else { $img.Height }
            $bmp = New-Object System.Drawing.Bitmap($targetW, $targetH, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
            $g = [System.Drawing.Graphics]::FromImage($bmp)
            try {
                if ($targetW -ne $img.Width -or $targetH -ne $img.Height) {
                    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBilinear
                    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
                    $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
                }
                $g.DrawImage($img, 0, 0, $targetW, $targetH)
            } finally {
                $g.Dispose()
            }
            $rect = New-Object System.Drawing.Rectangle(0, 0, $targetW, $targetH)
            $data = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
            try {
                # GDI+ rows are padded to 4 bytes; write tight BGR rows for the GIF encoder.
                $rowBytes = $targetW * 3
                $line = New-Object byte[] $rowBytes
                for ($y = 0; $y -lt $targetH; $y++) {
                    $ptr = [IntPtr]::Add($data.Scan0, $y * $data.Stride)
                    [System.Runtime.InteropServices.Marshal]::Copy($ptr, $line, 0, $rowBytes)
                    $fs.Write($line, 0, $rowBytes)
                }
            } finally {
                $bmp.UnlockBits($data)
            }
            $bmp.Dispose()
            $written++
        } finally {
            $img.Dispose()
        }
    }
} finally {
    $fs.Close()
}

Write-Output $written
