param (
    [string]$targetPluginBinPath
)

# Self-elevate the script if required
if (-Not ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole] 'Administrator')) {
	Write-Output "Elevation required!"
	if ([int](Get-CimInstance -Class Win32_OperatingSystem | Select-Object -ExpandProperty BuildNumber) -ge 6000) {
		Write-Output "Start self elevation..."
		$CommandLine = "-File `"" + $MyInvocation.MyCommand.Path + "`" " + "`"$targetPluginBinPath`""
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

	$nppPluginDir = "C:\Program Files\Notepad++\plugins"
	$copySrcFile = (Get-Item $targetPluginBinPath).FullName
	$copyDstDir = Join-Path -Path $nppPluginDir -ChildPath (Get-Item $targetPluginBinPath).BaseName
	
	Write-Host "Plugin Binary : '$copySrcFile'"
	Write-Host "Install Path  : '$copyDstDir'`n"

	if (-not (Test-Path -PathType Container -Path $copyDstDir)) {
		New-Item -ItemType Directory -Path $copyDstDir
	} else {
		if (-not (consoleChoice("WARN: Plugin is already installed. proceed anyway?"))) {
			throw
		}
	}

	Write-Host "`nInstalling... " -NoNewLine
	Copy-Item -ErrorAction Stop -Path $copySrcFile -Destination $copyDstDir -Force
	Write-Host "Success!" -ForegroundColor DarkGreen
	Start-Sleep -Seconds 1.0
}
catch
{
	Write-Host "Error!`n$_" -ForegroundColor Red
	consolePause("`nPress any key to exit...")
}

Exit