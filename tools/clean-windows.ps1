<#
.SYNOPSIS
    Removes DS5Dongle Windows build outputs and, optionally, its managed tools.

.DESCRIPTION
    By default, removes this checkout's build directory and UF2 files generated
    next to the Windows build script. Use explicit switches to also remove the
    Desktop UF2 copies or the builder-owned %USERPROFILE%\.ds5-build directory.

    System-wide tools installed through winget are deliberately left installed
    because they may be shared with other projects.

.PARAMETER Dependencies
    Also remove %USERPROFILE%\.ds5-build, including the managed Pico SDK, ARM
    toolchain, MinGW host compiler, portable tools, and standalone clone.
    Before any cleanup, check the clone for changes, stashes and commits
    absent from the last fetched remote-tracking refs. Back up local work
    outside .ds5-build or push it first. These checks do not contact a server.

.PARAMETER Desktop
    Also remove ds5-bridge UF2 files copied to the current user's Desktop.

.PARAMETER All
    Equivalent to specifying both -Dependencies and -Desktop in addition to the
    default local-output cleanup.

.PARAMETER Force
    Skip Git checks on the standalone clone and discard all local work.
    Path checks and PowerShell's -WhatIf and -Confirm still apply.

.EXAMPLE
    pwsh .\clean-windows.ps1

.EXAMPLE
    pwsh .\clean-windows.ps1 -All -WhatIf

.EXAMPLE
    pwsh .\clean-windows.ps1 -Dependencies
#>

[CmdletBinding(SupportsShouldProcess, ConfirmImpact = 'Medium')]
param(
    [switch]$Dependencies,
    [switch]$Desktop,
    [switch]$All,
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$Utf8NoBom = [System.Text.UTF8Encoding]::new($false)
[Console]::InputEncoding = $Utf8NoBom
[Console]::OutputEncoding = $Utf8NoBom
$OutputEncoding = $Utf8NoBom

function Info([string]$Message) {
    Write-Host "[ds5-clean] $Message" -ForegroundColor Cyan
}

function Ok([string]$Message) {
    Write-Host "[ds5-clean] $Message" -ForegroundColor Green
}

function Get-FullPath([string]$Path) {
    $fullPath = [IO.Path]::GetFullPath($Path)
    $rootPath = [IO.Path]::GetPathRoot($fullPath)
    if ([string]::Equals($fullPath, $rootPath,
            [StringComparison]::OrdinalIgnoreCase)) {
        return $fullPath
    }

    return $fullPath.TrimEnd(
        [IO.Path]::DirectorySeparatorChar,
        [IO.Path]::AltDirectorySeparatorChar)
}

# Build the entire plan before prompting for or deleting any item. In
# particular a refused -All must leave the local build and UF2s alone.
# A standalone script can itself live on the Desktop. Plan each path once.
$targets = [ordered]@{}

function Add-CleanupTarget {
    param(
        [string]$Root,
        [string]$Name,
        [string]$Description,
        [switch]$Directory
    )

    $parent = Get-FullPath $Root
    $path = Join-Path $parent $Name
    if (-not (Test-Path -LiteralPath $path)) {
        return
    }

    $item = Get-Item -LiteralPath $path -Force
    if ([IO.Path]::GetDirectoryName($item.FullName) -ne $parent -or $item.Name -ne $Name) {
        throw "Refusing to remove unexpected target '$($item.FullName)' under '$parent'."
    }
    if ($item.PSIsContainer -ne $Directory.IsPresent) {
        throw "Unexpected file or directory type at '$path'."
    }
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Refusing to remove reparse point '$path'."
    }
    $targets[$item.FullName] = [pscustomobject]@{
        Path = $item.FullName
        Directory = $Directory.IsPresent
        Description = $Description
    }
}

function Invoke-CloneGit([string]$Clone, [string[]]$GitArgs) {
    # Avoid an index refresh during -WhatIf. A failed check must never be
    # interpreted as an empty working tree or an empty list of commits.
    $result = & git --no-optional-locks -C $Clone @GitArgs 2>$null
    if ($LASTEXITCODE -ne 0) {
        throw "Could not verify '$Clone' with git $($GitArgs[0])."
    }
    return $result
}

function Assert-ManagedClone([string]$Clone) {
    if (-not (Test-Path -LiteralPath $Clone)) {
        return
    }
    $item = Get-Item -LiteralPath $Clone -Force
    if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Expected a regular managed clone directory at '$Clone'."
    }
    if ($Force) {
        Write-Warning "Skipping Git checks. Removing '$Clone' will discard all local work."
        return
    }

    try {
        if (-not (Test-Path -LiteralPath (Join-Path $Clone '.git') -PathType Container)) {
            throw "Cannot verify the managed clone at '$Clone' without a .git directory."
        }
        if (-not (Get-Command git -CommandType Application -ErrorAction SilentlyContinue)) {
            throw "Git is unavailable to inspect '$Clone'."
        }
        $top = Invoke-CloneGit $Clone @('rev-parse', '--show-toplevel')
        if (-not $top -or (Get-FullPath $top) -ne (Get-FullPath $Clone)) {
            throw "Git did not identify '$Clone' as the repository root."
        }
        if (Invoke-CloneGit $Clone @('status', '--porcelain', '--untracked-files=normal', '--ignore-submodules=none')) {
            throw "The managed clone at '$Clone' has uncommitted files."
        }
        if (Invoke-CloneGit $Clone @('stash', 'list', '-1', '--format=%H')) {
            throw "The managed clone at '$Clone' has a local stash."
        }
        if (-not (Invoke-CloneGit $Clone @('for-each-ref', '--count=1', '--format=%(refname)', 'refs/remotes/'))) {
            throw "Cannot verify local history in '$Clone' without remote-tracking refs."
        }
        # Include detached HEAD, other local branches and locally tagged work.
        # This offline check compares against the last fetched remote refs.
        $local = Invoke-CloneGit $Clone @('rev-list', '-1', 'HEAD', '--all', '--not', '--remotes')
        if ($local) {
            throw "Commit $local in '$Clone' is absent from all remote-tracking refs."
        }
    } catch {
        throw "$($_.Exception.Message) Back up local work outside .ds5-build or push the commits first. " +
              'Use -Force only if you intend to discard the entire clone.'
    }
}

if ($All) {
    $Dependencies = $true
    $Desktop = $true
}

$repoCandidate = Get-FullPath (Join-Path $PSScriptRoot '..')
$cmake = Join-Path $repoCandidate 'CMakeLists.txt'
if ((Test-Path -LiteralPath $cmake -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $repoCandidate 'src' 'main.cpp') -PathType Leaf) -and
        (Select-String -LiteralPath $cmake -Pattern '^\s*project\s*\(\s*"?ds5-bridge"?(?:\s|\))' -Quiet)) {
    Add-CleanupTarget -Root $repoCandidate -Name 'build' -Directory -Description 'repository build directory'
} else {
    Info 'No DS5Dongle checkout found next to this script. Skipping the build directory.'
}

$firmware = @('ds5-bridge.uf2', 'ds5-bridge-debug.uf2', 'ds5-bridge-wake.uf2')
foreach ($name in $firmware) {
    Add-CleanupTarget -Root $PSScriptRoot -Name $name -Description "generated firmware $name"
}

if ($Desktop) {
    $desktopPath = [Environment]::GetFolderPath('Desktop')
    if ([string]::IsNullOrWhiteSpace($desktopPath)) {
        Info 'Desktop path is unavailable. Skipping Desktop UF2 cleanup.'
    } else {
        foreach ($name in $firmware) {
            Add-CleanupTarget -Root $desktopPath -Name $name -Description "Desktop firmware $name"
        }
    }
}

if ($Dependencies) {
    if ([string]::IsNullOrWhiteSpace($env:USERPROFILE) -or
            -not [IO.Path]::IsPathFullyQualified($env:USERPROFILE)) {
        throw 'A fully qualified USERPROFILE is required for dependency cleanup.'
    }
    $profileRoot = Get-FullPath $env:USERPROFILE
    Add-CleanupTarget -Root $profileRoot -Name '.ds5-build' -Directory -Description 'builder dependency environment'
    Assert-ManagedClone (Join-Path $profileRoot '.ds5-build' 'DS5Dongle')
}

foreach ($target in $targets.Values) {
    if ($PSCmdlet.ShouldProcess($target.Path, "Remove $($target.Description)")) {
        Remove-Item -LiteralPath $target.Path -Recurse:$target.Directory -Force
        Ok "Removed $($target.Description) at $($target.Path)"
    }
}

if ($WhatIfPreference) {
    Ok 'Cleanup preview complete. No files were removed.'
} else {
    Ok 'Cleanup complete.'
}
