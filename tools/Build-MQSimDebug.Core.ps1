[CmdletBinding()]
param([string]$SourceRoot,[string]$OutputDirectory,[string]$ToolchainRoot,[switch]$PreflightOnly)
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot 'MQSim-Toolchain.ps1')
$settings=Import-PowerShellDataFile (Join-Path $PSScriptRoot 'MQSim.Build.psd1')
$projectRoot=Split-Path -Parent $PSScriptRoot
if (!$SourceRoot) {
    $SourceRoot=if ([IO.Path]::IsPathRooted($settings.SourceRoot)) { $settings.SourceRoot } else { Join-Path $projectRoot $settings.SourceRoot }
}
if (!$ToolchainRoot) { $ToolchainRoot=$settings.ToolchainRoot }
if (!$OutputDirectory) { $OutputDirectory=Join-Path $projectRoot ('reports\mqsim-lab\'+(Get-Date -Format 'yyyy-MM-dd')+'\debug-'+(Get-Date -Format 'HHmmss-fff')) }
$SourceRoot=(Resolve-Path -LiteralPath $SourceRoot).Path;$sourceDirectory=Join-Path $SourceRoot 'src'
if (!(Test-Path -LiteralPath $sourceDirectory -PathType Container)) { throw "MQSim src missing: $sourceDirectory" }
if (Test-Path -LiteralPath $OutputDirectory) { throw "Use a fresh output directory: $OutputDirectory" }
$null=New-Item -ItemType Directory -Path $OutputDirectory;$OutputDirectory=(Resolve-Path -LiteralPath $OutputDirectory).Path
$started=[DateTime]::UtcNow.ToString('o');$preflight=[ordered]@{status='FAIL';source_root=$SourceRoot;records=@()}
try {
    $environment=Get-MQSimToolchainEnvironment $ToolchainRoot;$compiler=$environment.Compiler;$preflight.environment=$environment
    $version=Invoke-MQSimTool $compiler @('--version') $OutputDirectory $environment;$preflight.records += $version
    if ($version.exit_code -ne 0) { throw "GCC cannot start: $($version.exit_code_hex) $($version.output)" }
    $tools=[ordered]@{}
    foreach ($name in @('cc1plus','as','collect2','ld')) {
        $probe=Invoke-MQSimTool $compiler @("-print-prog-name=$name") $OutputDirectory $environment;$preflight.records += $probe
        if ($probe.exit_code -ne 0) { throw "Cannot locate GCC child: $name" }
        $child=(Resolve-Path -LiteralPath $probe.output.Trim()).Path
        if (!$child.StartsWith($environment.Root+'\',[StringComparison]::OrdinalIgnoreCase)) { throw "Mixed GCC toolchain rejected: $name=$child" }
        $tools[$name]=$child
    }
    $preflight.tools=$tools
    $cc1=Invoke-MQSimTool $tools.cc1plus @('--help') $OutputDirectory $environment;$preflight.records += $cc1
    if ($cc1.exit_code -ne 0) { throw "cc1plus/DLL preflight failed: $($cc1.exit_code_hex). PATH=$($environment.Path). $($cc1.output)" }
    $testSource=Join-Path $OutputDirectory 'toolchain-test.cpp'
    @'
#include <iostream>
#include <stdexcept>
#include <vector>
int main() { try { std::vector<int> v{40,2}; throw std::runtime_error("UCRT64_OK"); } catch (const std::exception& e) { std::cout << e.what() << "\n"; return 0; } }
'@ | Set-Content -LiteralPath $testSource -Encoding utf8
    $testExe=Join-Path $OutputDirectory 'toolchain-test.exe'
    $testCompile=Invoke-MQSimTool $compiler @('-std=c++11','-O0','-g',$testSource,'-o',$testExe) $OutputDirectory $environment;$preflight.records += $testCompile
    if ($testCompile.exit_code -ne 0 -or !(Test-Path -LiteralPath $testExe)) { throw "Single-file C++ compile/link preflight failed: $($testCompile.exit_code_hex). $($testCompile.output)" }
    $testRun=Invoke-MQSimTool $testExe @() $OutputDirectory $environment;$preflight.records += $testRun
    if ($testRun.exit_code -ne 0 -or $testRun.output.Trim() -ne 'UCRT64_OK') { throw "UCRT64 runtime preflight failed: $($testRun.exit_code_hex). $($testRun.output)" }
    $preflight.status='PASS';$preflight | ConvertTo-Json -Depth 9 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'preflight.json') -Encoding utf8
    Write-Output "UCRT64 PREFLIGHT PASS: $compiler; $($tools.cc1plus)"
} catch {
    $preflight.error=$_.Exception.Message;$preflight | ConvertTo-Json -Depth 9 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'preflight.json') -Encoding utf8
    throw "MQSim build stopped BEFORE source compilation: $($_.Exception.Message)"
}
if ($PreflightOnly) { return }
$records=@();$objects=@();$sources=@(Get-ChildItem -LiteralPath $sourceDirectory -Recurse -Filter '*.cpp' -File | Sort-Object FullName)
foreach ($source in $sources) {
    $relative=[IO.Path]::GetRelativePath($sourceDirectory,$source.FullName);$object=Join-Path $OutputDirectory ('objects\'+[IO.Path]::ChangeExtension($relative,'.o'))
    $null=New-Item -ItemType Directory -Path (Split-Path -Parent $object) -Force
    $record=Invoke-MQSimTool $compiler @('-std=c++11','-O0','-g',"-I$sourceDirectory",'-c',$source.FullName,'-o',$object) $OutputDirectory $environment
    $record.source=$source.FullName;$record.source_sha256=(Get-FileHash -LiteralPath $source.FullName -Algorithm SHA256).Hash;$records += $record
    $records | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'compile.json') -Encoding utf8
    if ($record.exit_code -ne 0 -or !(Test-Path -LiteralPath $object)) { throw "Compile failed: $relative $($record.exit_code_hex) $($record.output)" }
    $objects += $object;if ($records.Count % 12 -eq 0) { Write-Output "Compiled $($records.Count)/$($sources.Count)" }
}
$executable=Join-Path $OutputDirectory 'MQSim.exe';$link=Invoke-MQSimTool $compiler ($objects+@('-o',$executable)) $OutputDirectory $environment
$link | ConvertTo-Json -Depth 7 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'link.json') -Encoding utf8
if ($link.exit_code -ne 0 -or !(Test-Path -LiteralPath $executable)) { throw "Link failed: $($link.exit_code_hex) $($link.output)" }
[ordered]@{started_utc=$started;finished_utc=[DateTime]::UtcNow.ToString('o');source_root=$SourceRoot;compiler=$compiler;version=$version.output;flags=@('-std=c++11','-O0','-g');assertions_enabled=$true;path_prefix=$environment.Paths;cpp_count=$sources.Count;compile_passed=$records.Count;link_exit_code=$link.exit_code;executable=$executable;executable_sha256=(Get-FileHash -LiteralPath $executable -Algorithm SHA256).Hash;preflight_status=$preflight.status;build_script_sha256=(Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA256).Hash;changes='Scoped child-process environment only; no system PATH/DLL/source/XML changes'} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'manifest.json') -Encoding utf8
Write-Output "DEBUG BUILD PASS: $($sources.Count) sources; $executable"
