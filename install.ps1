# Installs the latest NppDOOM release into Notepad++, picking the build for its CPU.
#   irm https://raw.githubusercontent.com/xorespesp/NppDOOM/main/install.ps1 | iex
# A Notepad++ under Program Files needs administrator rights for the copy only.
# Set `NPPDOOM_ZIP` to a local release zip to install that instead.

# A script block, so a download cut short fails to parse instead of running half.
& {
    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'    # Windows PowerShell downloads crawl with the progress bar
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

    $releaseUrl = 'https://github.com/xorespesp/NppDOOM/releases/latest/download'

    # A running Notepad++ comes first, so a portable copy gets the plugin too.
    function Find-Notepad {
        $installDir = (Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Notepad++' -ErrorAction SilentlyContinue).'(default)'
        $candidates = @(
            (Get-Process notepad++ -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Path)
            $(if ($installDir) { "$installDir\notepad++.exe" })
            "$env:ProgramFiles\Notepad++\notepad++.exe"
            "${env:ProgramFiles(x86)}\Notepad++\notepad++.exe"
        )
        $candidates | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    }

    # The machine field of the PE header. (x64 0x8664, x86 0x14C, ARM64 0xAA64)
    function Get-Machine([string]$exe) {
        $buffer = New-Object byte[] 4096
        $stream = [IO.File]::OpenRead($exe)
        try { [void]$stream.Read($buffer, 0, $buffer.Length) } finally { $stream.Dispose() }
        [BitConverter]::ToUInt16($buffer, [BitConverter]::ToInt32($buffer, 0x3C) + 4)
    }

    # Release zips are named after these.
    function Get-Arch([int]$machine) {
        switch ($machine) {
            0x8664 { 'x64' }
            0x14C  { 'x86' }
            0xAA64 { 'arm64' }
        }
    }

    function Test-Writable([string]$dir) {
        try {
            $probe = Join-Path $dir ([Guid]::NewGuid())
            [IO.File]::Create($probe).Dispose()
            Remove-Item -LiteralPath $probe
            $true
        }
        catch { $false }
    }

    function Quote([string]$text) { "'" + $text.Replace("'", "''") + "'" }

    try {
        $exe = Find-Notepad
        if (-not $exe) { throw 'Notepad++ not found. Start it and run this again.' }
        $machine = Get-Machine $exe
        $arch = Get-Arch $machine
        if (-not $arch) { throw ('{0} is built for a CPU NppDOOM has no build for. (machine 0x{1:X})' -f $exe, $machine) }
        $nppDir = Split-Path -Parent $exe
        $target = Join-Path $nppDir 'plugins\NppDOOM'

        # Notepad++ holds the DLLs while it runs, and loads plugins only at startup.
        while (Get-Process notepad++ -ErrorAction SilentlyContinue) {
            Read-Host 'Close Notepad++, then press Enter'
        }

        $work = Join-Path ([IO.Path]::GetTempPath()) ('NppDOOM-' + [Guid]::NewGuid())
        New-Item -ItemType Directory -Path $work | Out-Null
        try {
            $zip = $env:NPPDOOM_ZIP
            if (-not $zip) {
                $zipName = "NppDOOM_plugin_$arch.zip"
                $zip = Join-Path $work $zipName
                Write-Host "Downloading $releaseUrl/$zipName"
                Invoke-WebRequest -UseBasicParsing -Uri "$releaseUrl/$zipName" -OutFile $zip
            }
            $files = Join-Path $work 'files'
            Expand-Archive -LiteralPath $zip -DestinationPath $files
            $dll = Join-Path $files 'NppDOOM.dll'
            if (-not (Test-Path -LiteralPath $dll)) { throw "$zip has no NppDOOM.dll at its root." }
            if ((Get-Machine $dll) -ne $machine) { throw "$zip isn't the $arch build that $exe needs." }

            # Files are overwritten, never removed, as the plugin folder may hold the user's IWAD.
            $copy = '$ErrorActionPreference = ''Stop''; ' +
                "New-Item -ItemType Directory -Force -Path $(Quote $target) | Out-Null; " +
                "Copy-Item -Recurse -Force -Path $(Quote (Join-Path $files '*')) -Destination $(Quote $target)"
            if (Test-Writable $nppDir) {
                & ([ScriptBlock]::Create($copy))
            }
            else {
                Write-Host 'Asking for administrator rights to copy into the Notepad++ folder.'
                $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($copy))
                $process = Start-Process powershell -Verb RunAs -Wait -PassThru -WindowStyle Hidden -ArgumentList '-NoProfile', '-EncodedCommand', $encoded
                if ($process.ExitCode -ne 0) { throw "Copying into $target failed." }
            }

            $version = (Get-Item -LiteralPath $dll).VersionInfo.ProductVersion
            Write-Host "NppDOOM $version ($arch) installed in $target" -ForegroundColor Green
            Write-Host 'Start Notepad++ and pick Plugins > NppDOOM > Run DOOM.'
        }
        finally {
            Remove-Item -Recurse -Force -LiteralPath $work -ErrorAction SilentlyContinue
        }
    }
    catch {
        Write-Host "NppDOOM install failed: $_" -ForegroundColor Red
    }
}
