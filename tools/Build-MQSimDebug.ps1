[CmdletBinding()]
param([string]$SourceRoot,[string]$OutputDirectory,[string]$ToolchainRoot,[switch]$PreflightOnly)
& (Join-Path $PSScriptRoot 'Build-MQSimDebug.Core.ps1') @PSBoundParameters
