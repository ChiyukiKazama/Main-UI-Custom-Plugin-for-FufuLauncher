param([string]$OutputDirectory='')
. (Join-Path $PSScriptRoot '.github/ci/Common.ps1')
$pluginRoot=(Resolve-Path -LiteralPath $PSScriptRoot).Path
$dll=Join-Path $pluginRoot 'bin\x64\Release\MainUICustomizer.dll'
$config=Join-Path $pluginRoot 'config.ini'
if (-not (Test-Path -LiteralPath $dll -PathType Leaf)) { throw 'Build Release/x64 first.' }
$version=Get-SourceVersion $pluginRoot
Assert-PeDll $dll $version
$sourceHashes=@{}
foreach ($source in @($dll,$config)) { $sourceHashes[[IO.Path]::GetFileName($source)]=(Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash }
$dist=if($OutputDirectory){[IO.Path]::GetFullPath($OutputDirectory)}else{Join-Path $pluginRoot 'dist'}
if (-not (Test-Path -LiteralPath $dist)) { New-Item -ItemType Directory -Path $dist | Out-Null }
$zip=Join-Path $dist "MainUICustomizer-$version.zip"
$stagingZip=Join-Path $dist "MainUICustomizer-$version.building.zip"
if (Test-Path -LiteralPath $zip) { throw "Package already exists: $zip. Existing releases are preserved." }
if (Test-Path -LiteralPath $stagingZip) { throw "Staging package already exists: $stagingZip. Inspect it before retrying." }
try {
    Compress-Archive -LiteralPath @($dll,$config) -DestinationPath $stagingZip
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive=[IO.Compression.ZipFile]::OpenRead($stagingZip)
    try {
        $entries=@($archive.Entries | ForEach-Object FullName)
        if ($entries.Count -ne 2 -or -not ($entries -ccontains 'MainUICustomizer.dll') -or -not ($entries -ccontains 'config.ini')) {
            throw 'Package root must contain exactly MainUICustomizer.dll and config.ini.'
        }
        foreach ($name in $entries) {
            $stream=$archive.GetEntry($name).Open()
            try {
                $hasher=[Security.Cryptography.SHA256]::Create()
                try { $entryHash=[Convert]::ToHexString($hasher.ComputeHash($stream)) } finally { $hasher.Dispose() }
            } finally { $stream.Dispose() }
            if ($entryHash -cne $sourceHashes[$name]) { throw "Packaged file hash mismatch: $name" }
        }
    } finally { $archive.Dispose() }
    foreach ($source in @($dll,$config)) {
        if ((Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash -cne $sourceHashes[[IO.Path]::GetFileName($source)]) {
            throw "Source changed during packaging: $source. No release was published."
        }
    }
    Move-Item -LiteralPath $stagingZip -Destination $zip
} finally {
    if (Test-Path -LiteralPath $stagingZip) { Remove-Item -LiteralPath $stagingZip }
}
Get-Item -LiteralPath $zip | Select-Object FullName,Length
Get-FileHash -LiteralPath $zip -Algorithm SHA256 | Format-List Hash
