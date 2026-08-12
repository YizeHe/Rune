$ErrorActionPreference = "Continue"
Set-Location D:\grokbuild\groklang\Rune
$runc = ".\runec.exe"
$testDir = ".\tests"
$buildDir = ".\build"
$pass = 0; $fail = 0; $cfail = 0
$results = @()

$files = Get-ChildItem "$testDir\*.rune" | Where-Object { $_.Name -match '^(0[1-9]|[1-4][0-9]|50)_' } | Sort-Object Name

foreach ($f in $files) {
    $name = $f.BaseName
    $exe = "$buildDir\reg_$name.exe"
    $compileOut = & $runc $f.FullName -o $exe 2>&1
    if ($LASTEXITCODE -ne 0) {
        $cfail++
        $results += "$name : COMPILE FAIL"
        continue
    }
    & $exe 2>&1 | Out-Null
    if ($LASTEXITCODE -ne 0) {
        $fail++
        $results += "$name : RUNTIME FAIL"
    } else {
        $pass++
    }
}
Write-Host "REG RESULTS: $pass pass, $fail runtime fails, $cfail compile fails"
foreach ($r in $results) { Write-Host $r }
