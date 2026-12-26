# Shared by the gate and check-planted.ps1: a fuzz target's seed corpus.

# Copies the seeds of fuzz target $Name into $Corpus, an existing directory: the committed ones
# (fuzz\<name>\corpus) and the ones unit tests generated (FuzzCorpusTest and QicFuzzTest in
# src\capture write build\<preset>\fuzz-seeds\<name>), from every build directory. Presets
# generate the same files, so an equal name replaces the earlier copy. Returns the committed and
# generated files read and the files in the corpus.
function Copy-QiFuzzSeeds([string] $Root, [string] $Name, [string] $Corpus) {
    $committed = @()
    $generated = @()
    $folder = Join-Path $Root "fuzz\$Name\corpus"
    if (Test-Path -LiteralPath $folder) {
        $committed = @(Get-ChildItem -LiteralPath $folder -File -Force)
    }
    # No -Filter here: on a wildcard path it filters the folders the path names, not their content.
    if (Test-Path -LiteralPath (Join-Path $Root 'build')) {
        $generated = @(Get-ChildItem -Path (Join-Path $Root 'build\*\fuzz-seeds\*') -Directory |
                Where-Object { $_.Name -eq $Name } |
                ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -File -Force })
    }
    foreach ($file in $committed + $generated) {
        Copy-Item -LiteralPath $file.FullName -Destination $Corpus -Force
    }
    [pscustomobject]@{
        Committed = $committed.Count
        Generated = $generated.Count
        Corpus = @(Get-ChildItem -LiteralPath $Corpus -File -Force).Count
    }
}

# Throws when a seed generated for target $Name in any build directory is not in $Corpus. It walks
# the directories one by one, not with the wildcard path Copy-QiFuzzSeeds uses, so a path that
# matches nothing does not pass both.
function Assert-QiFuzzSeeds([string] $Root, [string] $Name, [string] $Corpus) {
    $build = Join-Path $Root 'build'
    if (-not (Test-Path -LiteralPath $build)) { return }
    $missing = @()
    foreach ($preset in @(Get-ChildItem -LiteralPath $build -Directory -Force)) {
        $folder = Join-Path $preset.FullName "fuzz-seeds\$Name"
        if (-not (Test-Path -LiteralPath $folder)) { continue }
        foreach ($file in @(Get-ChildItem -LiteralPath $folder -File -Force)) {
            if (-not (Test-Path -LiteralPath (Join-Path $Corpus $file.Name))) {
                $missing += "$($preset.Name)\$($file.Name)"
            }
        }
    }
    if ($missing.Count -gt 0) {
        throw "$Name starts without $($missing.Count) generated seeds: $($missing -join ', ')"
    }
}
