param (
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release"
)

# Self-elevate the script if required
if (-Not ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole] 'Administrator')) {
	Write-Output "Elevation required!"
	if ([int](Get-CimInstance -Class Win32_OperatingSystem | Select-Object -ExpandProperty BuildNumber) -ge 6000) {
		Write-Output "Start self elevation..."
		$CommandLine = "-File `"" + $MyInvocation.MyCommand.Path + "`" -Configuration " + $Configuration
		Start-Process -FilePath PowerShell.exe -ArgumentList $CommandLine -Verb Runas 
	}
	Exit
}

function consoleChoice([string]$promptMsg) {
	$choiceResult = $false
	Write-Host "$promptMsg [Y/N]" -NoNewLine -ForegroundColor Yellow -BackgroundColor Black
	:choiceLoop while ($true) { # https://stackoverflow.com/a/65454940
		switch ([console]::ReadKey($true).Key) {
			{ $_ -eq [System.ConsoleKey]::Y } {
				$choiceResult = $true
				break choiceLoop
			}
			{ $_ -eq [System.ConsoleKey]::N } {
				$choiceResult = $false
				break choiceLoop
			}
			default { [console]::beep(400, 200) }
		}
	}
	Write-Host "`n" -NoNewLine
	return $choiceResult
}


function consolePause([string]$promptMsg) {
	Write-Host "$promptMsg" -NoNewLine -ForegroundColor White -BackgroundColor Black
	[console]::ReadKey($true)
	Write-Host "`n" -NoNewLine
}

try
{
	Set-Location -LiteralPath $PSScriptRoot

	# Notepad++ loads plugins\NppDOOM\NppDOOM.dll, which looks for the engine DLL and the IWAD next to itself.
	$nppPluginDir = "C:\Program Files\Notepad++\plugins"
	$copyDstDir = Join-Path -Path $nppPluginDir -ChildPath "NppDOOM"
	$copySrcFiles = @(
		"bin\x64-$Configuration\NppDOOM.dll",
		"bin\x64-$Configuration\MJDOOM.dll",
		"resources\freedoom\freedoom1.wad"
	) | ForEach-Object { (Get-Item -ErrorAction Stop -LiteralPath $_).FullName }

	Write-Host "Plugin Files  :"
	$copySrcFiles | ForEach-Object { Write-Host "  '$_'" }
	Write-Host "Install Path  : '$copyDstDir'`n"

	if (-not (Test-Path -PathType Container -Path $copyDstDir)) {
		New-Item -ItemType Directory -Path $copyDstDir | Out-Null
	} else {
		if (-not (consoleChoice("WARN: Plugin is already installed. proceed anyway?"))) {
			throw
		}
	}

	Write-Host "`nInstalling... " -NoNewLine
	Copy-Item -ErrorAction Stop -LiteralPath $copySrcFiles -Destination $copyDstDir -Force
	Write-Host "Success!" -ForegroundColor DarkGreen
	Start-Sleep -Seconds 1.0
}
catch
{
	Write-Host "Error!`n$_" -ForegroundColor Red
	consolePause("`nPress any key to exit...")
}

Exit