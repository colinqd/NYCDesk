# 批量 OCR（Windows.Media.Ocr）：读一份 TSV（图片路径 + 输出名），每行写一个同名 .txt。
#
# 为什么用 PowerShell 而不是在 C++ 探针里调 WinRT：OCR 是**与被测链路无关**的第三方判读，
# 放在测试脚本里能随时替换/关掉；写进探针会让「量画质」这件事依赖一个可能需要语言包的组件。
# Windows PowerShell 5.1 没有 IAsyncOperation 的 GetAwaiter()，所以走 WindowsRuntimeSystemExtensions.AsTask。
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Runtime.WindowsRuntime | Out-Null
[Windows.Media.Ocr.OcrEngine, Windows.Foundation, ContentType = WindowsRuntime] | Out-Null
[Windows.Graphics.Imaging.BitmapDecoder, Windows.Foundation, ContentType = WindowsRuntime] | Out-Null
[Windows.Storage.StorageFile, Windows.Foundation, ContentType = WindowsRuntime] | Out-Null
$asTask = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and
    $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' })[0]
function Await($operation, $type) {
    $task = $asTask.MakeGenericMethod($type).Invoke($null, @($operation))
    $task.Wait(-1) | Out-Null
    $task.Result
}
$engine = [Windows.Media.Ocr.OcrEngine]::TryCreateFromUserProfileLanguages()
if ($null -eq $engine) {
    Write-Error "本机没有可用的 OCR 识别语言（Windows.Media.Ocr 返回 null）"
    exit 1
}
$manifest = $args[0]
$output = $args[1]
foreach ($line in (Get-Content -LiteralPath $manifest -Encoding UTF8)) {
    if ([string]::IsNullOrWhiteSpace($line)) { continue }
    $image, $name = $line -split "`t", 2
    $file = Await ([Windows.Storage.StorageFile]::GetFileFromPathAsync($image)) ([Windows.Storage.StorageFile])
    $stream = Await ($file.OpenAsync([Windows.Storage.FileAccessMode]::Read)) ([Windows.Storage.Streams.IRandomAccessStream])
    $decoder = Await ([Windows.Graphics.Imaging.BitmapDecoder]::CreateAsync($stream)) ([Windows.Graphics.Imaging.BitmapDecoder])
    $bitmap = Await ($decoder.GetSoftwareBitmapAsync()) ([Windows.Graphics.Imaging.SoftwareBitmap])
    $result = Await ($engine.RecognizeAsync($bitmap)) ([Windows.Media.Ocr.OcrResult])
    [System.IO.File]::WriteAllText((Join-Path $output ($name + ".txt")), $result.Text,
        [System.Text.Encoding]::UTF8)
}
Write-Output "ocr_done"
