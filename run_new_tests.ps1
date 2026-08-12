$ErrorActionPreference = "Continue"
Set-Location D:\grokbuild\groklang\Rune

$runc = ".\runec.exe"
$testDir = ".\tests"
$buildDir = ".\build"
$pass = 0
$fail = 0
$cfail = 0
$results = @()

# Test new files 51-81
$files = Get-ChildItem "$testDir\*.rune" | Where-Object { $_.Name -match '^(5[1-9]|6[0-9]|7[0-9]|8[0-9])_' } | Sort-Object Name

foreach ($f in $files) {
    $name = $f.BaseName
    $exe = "$buildDir\new_$name.exe"
    Write-Host -NoNewline "$name ... "

    $compileOut = & $runc $f.FullName -o $exe 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host "COMPILE FAIL"
        $cfail++
        $results += "$name : COMPILE FAIL"
        continue
    }

    & $exe 2>&1 | Out-Null
    if ($LASTEXITCODE -ne 0) {
        Write-Host "RUNTIME FAIL (exit $LASTEXITCODE)"
        $fail++
        $results += "$name : RUNTIME FAIL"
    } else {
        Write-Host "PASS"
        $pass++
        $results += "$name : PASS"
    }
}

Write-Host ""
Write-Host "========================================"
Write-Host "NEW TESTS: $pass passed, $fail runtime fails, $cfail compile fails"
Write-Host "========================================"
foreach ($r in $results) { Write-Host $r }
