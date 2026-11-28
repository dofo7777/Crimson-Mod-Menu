# 使用 CDKit 提取指定原生事件的音库，调用其解码器生成 PCM 和对象证据。
# Extract selected native event banks with CDKit and use its decoder to generate PCM and object evidence.
[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$CdkitRoot)
$ErrorActionPreference = 'Stop'
$audioProject = Split-Path -Parent $PSScriptRoot
$audioKit = [System.IO.Path]::GetFullPath($CdkitRoot)
$audioBin = Join-Path $audioKit 'build\release\bin'
$audioOut = Join-Path $audioProject 'build\native-audio'
$audioManifestPath = Join-Path $audioProject 'src\resources\audio\manifest.json'
$audioManifest = Get-Content -LiteralPath $audioManifestPath -Raw | ConvertFrom-Json
New-Item -ItemType Directory -Path $audioOut -Force | Out-Null

# 复用项目工具链和项目内临时目录；基线构建及测试必须成功。
# Reuse the project toolchain and local temporary directory; the baseline build and tests must succeed.
. (Join-Path $PSScriptRoot 'build.ps1')
$audioCompilerArgs = @('/nologo','/std:c++latest','/EHsc','/MD','/O2','/utf-8',
    ('/I'+(Join-Path $audioKit 'core\include')),('/I'+(Join-Path $audioKit 'host')),
    ('/I'+(Join-Path $audioKit 'third_party\vgmstream\src')),
    ('/Fo'+$audioOut+'\'),('/Fe'+(Join-Path $audioOut 'native-audio-export.exe')),
    (Join-Path $audioProject 'scripts\native-audio-export.cpp'),(Join-Path $audioKit 'host\audio_decode.cpp'),
    '/link',(Join-Path $audioBin 'cdf_core.lib'),(Join-Path $audioBin 'libvgmstream.lib'),
    (Join-Path $audioKit 'build\release\third_party\vgmstream\ext_libs\libvorbis.lib'))
& $tc.Compiler @audioCompilerArgs
if ($LASTEXITCODE) { throw 'CDKit audio helper build failed' }
$env:PATH = $audioBin+';'+$env:PATH
$audioEvents = @('ui__button__default','ui__quantity__control','ui_menu_tab_sub',
    'ui__button__click__a','ui__button__click__x','ui__button__click__b','ui__button__click__tick',
    'ui_button_click_control','ui__menu__open','ui__menu__close','ui__menu__tep',
    'ui__modal_message__open','ui__modal_message__close','ui__button__qte__mute')
$audioCli = Join-Path $audioBin 'cdkit-cli.exe'
foreach ($audioEvent in $audioEvents) {
    $audioTree = & $audioCli bnk $audioEvent --hierarchy
    if ($LASTEXITCODE) { throw "Bank lookup failed: $audioEvent" }
    $audioTree | Set-Content -LiteralPath (Join-Path $audioOut ($audioEvent+'.tree.txt')) -Encoding utf8
    $audioBank = [regex]::Match(($audioTree -join "`n"),'is in (soundcommon/windows/[0-9]+\.bnk)').Groups[1].Value
    if (-not $audioBank) { throw "Missing bank: $audioEvent" }
    & $audioCli extract $audioBank $audioOut
    if ($LASTEXITCODE) { throw "Bank extraction failed: $audioEvent" }
    # 音库内容变化时先重新核对增益、音高和层级，禁止沿用旧版本播放参数。
    # Re-audit gain, pitch and hierarchy when bank contents change instead of retaining obsolete playback parameters.
    $audioRecipe = $audioManifest.events | Where-Object { $_.event -eq $audioEvent }
    $audioBankHash = (Get-FileHash -LiteralPath (Join-Path $audioOut $audioBank) -Algorithm SHA256).Hash.ToLowerInvariant()
    if (-not $audioRecipe -or $audioRecipe.bank -ne $audioBank -or $audioRecipe.bank_sha256 -ne $audioBankHash) {
        throw "Native bank changed; audit the event recipe before exporting: $audioEvent"
    }
    & (Join-Path $audioOut 'native-audio-export.exe') (Join-Path $audioOut $audioBank) (Join-Path $audioProject 'src\resources\audio') |
        Set-Content -LiteralPath (Join-Path $audioOut ($audioEvent+'.objects.txt')) -Encoding utf8
    if ($LASTEXITCODE) { throw "Bank decode failed: $audioEvent" }
}

# 导出结果必须与已审查的 PCM 校验值一致，解码器升级后需显式审核差异。
# Exports must match reviewed PCM hashes; decoder upgrades require an explicit review of changed output.
foreach ($audioMedia in $audioManifest.media) {
    $audioWave = Join-Path $audioProject ('src\resources\audio\'+$audioMedia.file)
    if ((Get-FileHash -LiteralPath $audioWave -Algorithm SHA256).Hash.ToLowerInvariant() -ne $audioMedia.sha256) {
        throw "Decoded PCM changed; review before embedding: $($audioMedia.file)"
    }
}
