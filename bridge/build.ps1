$ErrorActionPreference='Stop'
$csc = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
if (!(Test-Path -LiteralPath $csc)) { throw 'The Windows .NET Framework C# compiler could not be found.' }
$dist = New-Item -ItemType Directory -Force (Join-Path $PSScriptRoot '../dist')
$source = @('SteamDownloadBridge','BridgeLanguage','SteamData','SteamLiveProgress',
    'SteamLogonStartup','SteamAchievements','BridgeUpdater','BridgeDashboard') | ForEach-Object {Join-Path $PSScriptRoot "$_.cs"}
$icon = Join-Path $PSScriptRoot 'SteamPSPBridge.ico'
$artwork = Join-Path $PSScriptRoot 'SteamPSPBridge-dashboard.png'
$exe = Join-Path $dist.FullName 'SteamPSPBridge.exe'
& $csc /nologo /target:winexe /optimize+ /define:TRACE "/out:$exe" "/win32icon:$icon" "/resource:$artwork,SPSPB.Dashboard.png" /r:System.Windows.Forms.dll /r:System.Drawing.dll /r:System.Web.Extensions.dll $source
exit $LASTEXITCODE
