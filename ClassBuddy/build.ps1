# build.ps1 - ClassBuddy build script (ASCII only, safe for PS5 ANSI parsing)
# Usage: & ".\ClassBuddy\build.ps1" (run from repo root)
$ErrorActionPreference = 'Continue'
$gcc32 = 'C:\msys64\mingw32\bin\i686-w64-mingw32-gcc.exe'
$dir = $PSScriptRoot
$log = Join-Path $env:TEMP 'cb_build.log'
$lines = New-Object System.Collections.Generic.List[string]

# IMPORTANT: gcc subprocesses (cc1/as/ld) need these runtime DLL dirs on PATH,
# otherwise they die with 0xC0000135 silently.
$env:PATH = 'C:\msys64\mingw32\bin;C:\msys64\mingw64\bin;C:\msys64\usr\bin;' + $env:PATH

function LogLine($s) {
    $lines.Add((Get-Date -Format 'HH:mm:ss') + ' ' + $s)
    Write-Output $s
}

if (-not (Test-Path $gcc32)) {
    LogLine "ERROR: compiler not found: $gcc32"
    Set-Content -Path $log -Value $lines -Encoding UTF8
    exit 1
}

New-Item -ItemType Directory -Force -Path "$dir\bin" | Out-Null
$fail = 0

# ---------------- Agent (console debug build) ----------------
LogLine '=== build ClassBuddyAgent.exe (i686, console) ==='
$out1 = & $gcc32 '-O2' '-Wall' '-std=c11' '-static' `
    '-o' "$dir\bin\ClassBuddyAgent.exe" `
    "$dir\agent\main.c" "$dir\agent\net.c" "$dir\agent\exec.c" `
    "$dir\agent\json.c" "$dir\agent\util.c" `
    "$dir\agent\bridge.c" "$dir\agent\inject.c" "$dir\agent\watch.c" `
    "-I$dir\shared" "-I$dir\agent" `
    '-lws2_32' '-luser32' '-lgdi32' '-ladvapi32' '-lshell32' 2>&1
$e1 = $LASTEXITCODE
foreach ($l in $out1) { LogLine ("  " + $l) }
LogLine "AGENT_EXIT=$e1"
if ($e1 -ne 0) { $fail = 1 }
else {
    $f = Get-Item "$dir\bin\ClassBuddyAgent.exe"
    LogLine ("OK agent: {0} bytes" -f $f.Length)
}

# ---------------- Hook DLL ----------------
LogLine '=== build ClassBuddyHook.dll (i686, shared) ==='
$out2 = & $gcc32 '-O2' '-Wall' '-std=c11' '-shared' '-static' '-static-libgcc' `
    '-Wl,--kill-at' `
    '-o' "$dir\bin\ClassBuddyHook.dll" `
    "$dir\hook\dllmain.c" "$dir\hook\hooks.c" "$dir\hook\hookengine.c" `
    "$dir\hook\cbctx.c" "$dir\hook\gbwin.c" `
    "-I$dir\shared" "-I$dir\hook" `
    '-luser32' '-lgdi32' '-ladvapi32' '-lws2_32' 2>&1
$e2 = $LASTEXITCODE
foreach ($l in $out2) { LogLine ("  " + $l) }
LogLine "HOOK_EXIT=$e2"
if ($e2 -ne 0) { $fail = 1 }
else {
    $f = Get-Item "$dir\bin\ClassBuddyHook.dll"
    LogLine ("OK hook: {0} bytes" -f $f.Length)
}

# ---------------- Loader (injector) ----------------
LogLine '=== build CBLoader.exe (i686, console) ==='
$out4 = & $gcc32 '-O2' '-Wall' '-std=c11' '-static' `
    '-o' "$dir\bin\CBLoader.exe" `
    "$dir\loader\CBLoader.c" "$dir\agent\inject.c" "$dir\agent\util.c" `
    "-I$dir\shared" "-I$dir\agent" `
    '-ladvapi32' '-luser32' 2>&1
$e4 = $LASTEXITCODE
foreach ($l in $out4) { LogLine ("  " + $l) }
LogLine "LOADER_EXIT=$e4"
if ($e4 -ne 0) { $fail = 1 }
else {
    $f = Get-Item "$dir\bin\CBLoader.exe"
    LogLine ("OK loader: {0} bytes" -f $f.Length)
}

# ---------------- Agent window build (no console, for deployment) ----------------
LogLine '=== build ClassBuddyAgent-win.exe (i686, windows subsystem) ==='
$out6 = & $gcc32 '-O2' '-Wall' '-std=c11' '-static' '-mwindows' `
    '-o' "$dir\bin\ClassBuddyAgent-win.exe" `
    "$dir\agent\main.c" "$dir\agent\net.c" "$dir\agent\exec.c" `
    "$dir\agent\json.c" "$dir\agent\util.c" `
    "$dir\agent\bridge.c" "$dir\agent\inject.c" "$dir\agent\watch.c" `
    "-I$dir\shared" "-I$dir\agent" `
    '-lws2_32' '-luser32' '-lgdi32' '-ladvapi32' '-lshell32' 2>&1
$e6 = $LASTEXITCODE
foreach ($l in $out6) { LogLine ("  " + $l) }
LogLine "AGENTWIN_EXIT=$e6"
if ($e6 -ne 0) { $fail = 1 }
else {
    $f = Get-Item "$dir\bin\ClassBuddyAgent-win.exe"
    LogLine ("OK agent-win: {0} bytes" -f $f.Length)
}

# ---------------- Copy deploy payload to ClassKit ----------------
$payload = Join-Path (Split-Path $PSScriptRoot -Parent) 'payload\ClassBuddy'
New-Item -ItemType Directory -Force -Path $payload | Out-Null
$copied = 0
# deploy uses the windowed agent (no console window on student machines)
$winAgent = Join-Path "$dir\bin" 'ClassBuddyAgent-win.exe'
if (Test-Path $winAgent) {
    Copy-Item $winAgent -Destination (Join-Path $payload 'ClassBuddyAgent.exe') -Force
    $copied++
}
foreach ($n in @('ClassBuddyHook.dll', 'CBLoader.exe')) {
    $src = Join-Path "$dir\bin" $n
    if (Test-Path $src) {
        Copy-Item $src -Destination $payload -Force
        $copied++
    }
}
LogLine "payload: $copied files -> $payload"

if ($fail -eq 0) { LogLine 'BUILD OK' } else { LogLine 'BUILD FAILED' }
Set-Content -Path $log -Value $lines -Encoding UTF8
if ($fail -ne 0) { exit 1 }
exit 0
