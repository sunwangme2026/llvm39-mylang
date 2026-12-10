# mylang 冒烟测试：编译 examples\*.my、运行，并与 .expected 对比输出。
# 退出码默认要求 0；若存在 examples\<名字>.exit，则按里面的数字比对。
# 若存在 examples\<名字>.in，会把它作为标准输入喂给程序。
$ErrorActionPreference = 'Continue'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$ml = 'D:\ll39\bin\mylang.exe'
if (-not (Test-Path $ml)) { Write-Host "mylang.exe not found, run build.bat first"; exit 1 }

$out = Join-Path $here 'out'
New-Item -ItemType Directory -Force $out | Out-Null

$failed = 0
foreach ($src in Get-ChildItem (Join-Path $here 'examples\*.my')) {
    $name = $src.BaseName
    Write-Host "=== $name"
    $exe = Join-Path $out "$name.exe"
    $buildOut = & $ml build $src.FullName -o $exe 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host "    BUILD FAILED"; $buildOut | ForEach-Object { "      $_" }
        $failed++; continue
    }

    $inPath = Join-Path $here "examples\$name.in"
    if (Test-Path $inPath) {
        $actual = (Get-Content $inPath -Raw) | & $exe 2>&1 | Out-String
    } else {
        $actual = & $exe 2>&1 | Out-String
    }
    $code = $LASTEXITCODE

    $expectedCode = 0
    $exitPath = Join-Path $here "examples\$name.exit"
    if (Test-Path $exitPath) { $expectedCode = [int]((Get-Content $exitPath -Raw).Trim()) }
    if ($code -ne $expectedCode) {
        Write-Host "    EXIT CODE $code, expected $expectedCode"
        $failed++
    }

    $expectedPath = Join-Path $here "examples\$name.expected"
    if (Test-Path $expectedPath) {
        $expected = Get-Content $expectedPath -Raw
        if (($actual -replace "`r", '') -ne ($expected -replace "`r", '')) {
            Write-Host "    OUTPUT MISMATCH"
            Write-Host "    expected:"; $expected -split "`n" | ForEach-Object { "      $_" }
            Write-Host "    actual:";   $actual   -split "`n" | ForEach-Object { "      $_" }
            $failed++
        } elseif ($code -eq $expectedCode) {
            Write-Host "    ok"
        }
    } elseif ($code -eq $expectedCode) {
        Write-Host "    ok (no .expected)"
    }
}

if ($failed -gt 0) { Write-Host ""; Write-Host "$failed test(s) failed"; exit 1 }
Write-Host ""
Write-Host "all examples built, ran, and matched .expected"
