# 文件用途：将玩家默认配置模板转换为编译期嵌入字节数组（对齐 CrimsonRoute 机制）
# File purpose: converts the default player config template into an embedded compile-time byte array (aligned with CrimsonRoute)
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$InputPath,
    [Parameter(Mandatory = $true)]
    [string]$OutputPath
)

$ErrorActionPreference = "Stop"
$resolvedInput = (Resolve-Path -LiteralPath $InputPath).Path
$bytes = [System.IO.File]::ReadAllBytes($resolvedInput)
$outputDirectory = [System.IO.Path]::GetDirectoryName([System.IO.Path]::GetFullPath($OutputPath))
if (-not (Test-Path -LiteralPath $outputDirectory)) {
    [System.IO.Directory]::CreateDirectory($outputDirectory) | Out-Null
}

$builder = [System.Text.StringBuilder]::new()
[void]$builder.AppendLine("#pragma once")
[void]$builder.AppendLine("")
[void]$builder.AppendLine("// 自动生成的内置默认配置模板（来源于 config/CrimsonModMenu.ini）")
[void]$builder.AppendLine("// Auto-generated built-in default config template (sourced from config/CrimsonModMenu.ini)")
[void]$builder.AppendLine("namespace cmm_generated {")
[void]$builder.AppendLine("inline constexpr unsigned char kDefaultConfig[] = {")
for ($index = 0; $index -lt $bytes.Length; $index += 16) {
    $end = [Math]::Min($index + 16, $bytes.Length)
    $values = for ($cursor = $index; $cursor -lt $end; ++$cursor) {
        "0x{0:x2}" -f $bytes[$cursor]
    }
    [void]$builder.Append("    ")
    [void]$builder.Append(($values -join ", "))
    [void]$builder.AppendLine(",")
}
[void]$builder.AppendLine("    0x00")
[void]$builder.AppendLine("};")
[void]$builder.AppendLine("}  // namespace cmm_generated")

$utf8WithoutBom = [System.Text.UTF8Encoding]::new($false)
[System.IO.File]::WriteAllText([System.IO.Path]::GetFullPath($OutputPath), $builder.ToString(), $utf8WithoutBom)
