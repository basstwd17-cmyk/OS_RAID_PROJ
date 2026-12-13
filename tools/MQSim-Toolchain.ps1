function Get-MQSimToolchainEnvironment([string]$ToolchainRoot) {
    $root = (Resolve-Path -LiteralPath $ToolchainRoot).Path
    $bin = Join-Path $root 'bin'
    $paths = @($bin, (Join-Path (Split-Path -Parent $root) 'usr\bin'), (Join-Path $env:SystemRoot 'System32'), $env:SystemRoot)
    foreach ($directory in $paths) { if (!(Test-Path -LiteralPath $directory -PathType Container)) { throw "Missing toolchain/PATH directory: $directory" } }
    $dlls = @('libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll')
    foreach ($name in @('g++.exe')+$dlls) {
        $file = Join-Path $bin $name
        if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "UCRT64 component missing: $file. Repair the matching official MSYS2 UCRT64 package; no alternate DLL is used." }
    }
    if (!('MQSimNativeErrorMode' -as [type])) { Add-Type 'using System.Runtime.InteropServices; public static class MQSimNativeErrorMode { [DllImport("kernel32.dll")] public static extern uint SetErrorMode(uint mode); }' }
    return [ordered]@{Root=$root;Compiler=(Join-Path $bin 'g++.exe');Path=($paths -join ';');Paths=$paths;DLLs=@($dlls | ForEach-Object { Get-FileHash -LiteralPath (Join-Path $bin $_) -Algorithm SHA256 })}
}
function Invoke-MQSimTool([string]$Executable,[string[]]$Arguments,[string]$WorkingDirectory,$Environment) {
    $start=[Diagnostics.ProcessStartInfo]::new()
    $start.FileName=$Executable;$start.WorkingDirectory=$WorkingDirectory
    $start.UseShellExecute=$false;$start.CreateNoWindow=$true
    $start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    foreach ($argument in $Arguments) { $start.ArgumentList.Add($argument) }
    # Native Windows PATH, inherited unchanged by GCC, cc1plus, assembler and linker.
    $start.Environment['PATH']=$Environment.Path
    foreach ($name in @('GCC_EXEC_PREFIX','COMPILER_PATH','LIBRARY_PATH','CPATH','CPLUS_INCLUDE_PATH','C_INCLUDE_PATH')) { $null=$start.Environment.Remove($name) }
    # Inherited by children: loader failures become exit codes, not modal popups.
    $oldMode=[MQSimNativeErrorMode]::SetErrorMode(0x0001 -bor 0x0002 -bor 0x8000)
    try {
        $process=[Diagnostics.Process]::new();$process.StartInfo=$start;$null=$process.Start()
        $stdout=$process.StandardOutput.ReadToEndAsync();$stderr=$process.StandardError.ReadToEndAsync();$process.WaitForExit()
        return [ordered]@{command=@($Executable)+$Arguments;cwd=$WorkingDirectory;path=$Environment.Path;exit_code=$process.ExitCode;exit_code_hex=('0x{0:X8}' -f ($process.ExitCode -band 0xFFFFFFFFL));output=($stdout.GetAwaiter().GetResult()+$stderr.GetAwaiter().GetResult())}
    } finally { $null=[MQSimNativeErrorMode]::SetErrorMode($oldMode) }
}
