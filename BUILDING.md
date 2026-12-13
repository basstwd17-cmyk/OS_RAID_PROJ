# Windows UCRT64 Debug build

Requires Windows, PowerShell 7+, and matching MSYS2 UCRT64 GCC/runtime packages.
The validated compiler is GCC/gcc-libs 16.2.0-3. Use official MSYS2 packages;
do not download loose DLLs or mix MinGW variants.

After cloning this branch:

~~~powershell
pwsh -File ./tools/Build-MQSimDebug.ps1
~~~

The default source is this checkout, independently of the caller's directory.
The default toolchain is C:\msys64\ucrt64. For another installation:

~~~powershell
pwsh -File ./tools/Build-MQSimDebug.ps1 -ToolchainRoot 'D:\msys64\ucrt64' -OutputDirectory './local-debug-run'
~~~

-SourceRoot selects another checkout. -PreflightOnly runs DLL/tool path checks
and a single-file C++ compile/link/run. Every output directory must be new.
Default output is an ignored reports/mqsim-lab timestamped directory.
Existing simulator executables and objects are never overwritten.

Keep Build-MQSimDebug.ps1, Build-MQSimDebug.Core.ps1, MQSim-Toolchain.ps1 and
MQSim.Build.psd1 together. The launcher passes the same scoped UCRT64 PATH to
GCC and all children, rejects child tools outside that root, checks cc1plus and
runtime DLLs, and runs an exception-using C++ executable before MQSim compilation.
Failures stop before source compilation. preflight.json, compile.json, link.json
and manifest.json record the commands, exit codes, environment and file hashes.
C++11 -O0 -g retains assertions.

System/user PATH and installed DLLs are not modified. Use that same UCRT64 bin
directory in the simulator's runtime process environment. The legacy Makefile
uses unqualified g++ and -O3 -g; it is not this Windows Debug entry point.

Large traces, logs, temporary experiment XML and binaries are intentionally
omitted. Use external workloads or the existing examples. Existing tracked
defaults remain; the optional prefill flag is off. See
[integration and validation](docs/mapping-prefill-gc-eol.md).
