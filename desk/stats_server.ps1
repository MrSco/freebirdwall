<#
.SYNOPSIS
Keeps a FreeBirdWall's stats in a folder on a Windows PC, with a tray icon.

.DESCRIPTION
The Windows version of desk/stats_server.py: nothing to install first, the same
answers to the wall and the same files. Works in the PowerShell that comes with
Windows (5.1) and in PowerShell 7.

Set it up on the PC that is always on (Windows asks for permission):

    powershell -ExecutionPolicy Bypass -File stats_server.ps1 -Install -Dir D:\Backups\FreeBirdWall

-Dir may be a share of that PC (\\ThisPC\Share\Folder). Without any option the
script asks for the folder. It then

  - copies itself to "C:\Program Files\FreeBirdWall";
  - starts the server with Windows, before anyone signs in, as the limited
    account LOCAL SERVICE, which may write in that folder and nowhere else;
  - lets the local network, and only that, reach its port;
  - puts an icon in the tray of whoever signs in: is it running, when was the
    last backup, the address for the wall, the folder, start, stop, uninstall.

Then enter the address it shows under Stats > Persistence & backup on the wall.

.PARAMETER Dir
The folder for checkpoint.fwan (the last backup) and meta.json.
.PARAMETER Port
The port to listen on (8090).
.PARAMETER Install
Sets everything up as above; again with another -Dir or -Port to change them.
.PARAMETER Uninstall
Takes all of that away again. The backups stay.
.PARAMETER Serve
Only runs the server in this window, until Ctrl+C.
.PARAMETER Address
For -Serve: the address to listen on (0.0.0.0, every network card).
.PARAMETER Tray
Only shows the tray icon.
.PARAMETER Wait
Keeps the window open at the end, to read it.
#>
[CmdletBinding()]
param(
    [string]$Dir,
    [ValidateRange(1, 65535)][int]$Port = 8090,
    [switch]$Install,
    [switch]$Uninstall,
    [switch]$Serve,
    [string]$Address = '0.0.0.0',
    [switch]$Tray,
    [switch]$Wait
)
Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'

$MaxBytes = 16384                       # as stats_server.py, and as the wall's largest checkpoint
$MaxHead = 8192
$TaskName = 'FreeBirdWallStatsBackup'
$RuleName = 'FreeBirdWallStatsBackup'
$Title = 'FreeBirdWall backup'
$ProgramDir = if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'settings.json')) { $PSScriptRoot } else { Join-Path $env:ProgramFiles 'FreeBirdWall' }
$Program = Join-Path $ProgramDir 'stats_server.ps1'
$SettingsFile = Join-Path $ProgramDir 'settings.json'
$Shortcuts = @(
    (Join-Path ([Environment]::GetFolderPath('CommonStartup')) "$Title.lnk"),
    (Join-Path ([Environment]::GetFolderPath('CommonPrograms')) "$Title.lnk"))

function Get-Settings {
    if (-not (Test-Path -LiteralPath $SettingsFile)) { return $null }
    $s = Get-Content -LiteralPath $SettingsFile -Raw | ConvertFrom-Json
    @{ Dir = [string]$s.dir; Port = [int]$s.port }
}

# ---------------------------------------------------------------- the server

function Get-UnixTime { [long][Math]::Floor(([DateTime]::UtcNow - [DateTime]'1970-01-01').TotalSeconds) }

# Puts a finished file in the place of the old one in one step: a power cut
# leaves the old or the new backup, never half of one.
function Write-Whole([string]$Path, [byte[]]$Bytes) {
    $new = "$Path.tmp"
    [IO.File]::WriteAllBytes($new, $Bytes)
    if ([IO.File]::Exists($Path)) { [IO.File]::Replace($new, $Path, [NullString]::Value) } else { [IO.File]::Move($new, $Path) }
}

# What /health tells is kept in memory: a look every few seconds must not keep
# a sleeping disk awake.
function Read-State($Server) {
    $Server.Known = [IO.Directory]::Exists($Server.Dir)
    if (-not $Server.Known) { return }
    $try = Join-Path $Server.Dir 'write-test.tmp'
    try { [IO.File]::WriteAllText($try, ''); [IO.File]::Delete($try); $Server.Writable = $true } catch { $Server.Writable = $false }
    $file = New-Object IO.FileInfo $Server.File
    $Server.Bytes = if ($file.Exists) { $file.Length } else { 0 }
    try {
        $meta = [IO.File]::ReadAllText($Server.Meta) | ConvertFrom-Json
        $Server.Backups = [long]$meta.backups
        $Server.Updated = [long]$meta.updated
    } catch { }                         # none yet, or damaged: the counts start over
}

function Send-Reply($Conn, [int]$Code, [string]$Type, [byte[]]$Body) {
    $reason = switch ($Code) { 200 { 'OK' } 400 { 'Bad Request' } 404 { 'Not Found' } 405 { 'Method Not Allowed' } 500 { 'Internal Server Error' } 503 { 'Service Unavailable' } }
    $head = "HTTP/1.1 $Code $reason`r`nContent-Type: $Type`r`nContent-Length: $($Body.Length)`r`nCache-Control: no-store`r`nConnection: close`r`n`r`n"
    $all = [Text.Encoding]::ASCII.GetBytes($head) + $Body
    $Conn.Replied = $true
    [void]$Conn.Socket.Send($all)
    $Conn.Socket.Shutdown([Net.Sockets.SocketShutdown]::Send)
    $Conn.Until = [DateTime]::UtcNow.AddSeconds(2)         # for the rest of a refused upload, so that the answer arrives
}

function Send-Json($Conn, [int]$Code, $Object) {
    Send-Reply $Conn $Code 'application/json' ([Text.Encoding]::UTF8.GetBytes((ConvertTo-Json $Object -Compress)))
}

function Send-Error($Conn, [int]$Code, [string]$Why) { Send-Json $Conn $Code ([ordered]@{ error = $Why }) }

function Invoke-Get($Server, $Conn, [string]$Path) {
    if ($Path -eq '' -or $Path -eq '/health') {
        if (-not $Server.Known) { Read-State $Server }
        return Send-Json $Conn 200 ([ordered]@{ ok = $true; has_checkpoint = $Server.Bytes -gt 0; bytes = $Server.Bytes
                updated = $Server.Updated; backups = $Server.Backups; folder = $Server.Known; writable = $Server.Writable })
    }
    if (-not $Path.EndsWith('/checkpoint')) { return Send-Error $Conn 404 'not found' }
    # "None saved yet" lets the wall start a new history here. A folder that is
    # away (a drive not ready after a power cut) or a locked file must not say so.
    if (-not [IO.Directory]::Exists($Server.Dir)) { return Send-Error $Conn 503 'the backup folder is not there' }
    try { $blob = [IO.File]::ReadAllBytes($Server.File) }
    catch [IO.FileNotFoundException] { return Send-Error $Conn 404 'no checkpoint saved yet' }
    Send-Reply $Conn 200 'application/octet-stream' $blob
}

function Invoke-Put($Server, $Conn, [byte[]]$Blob) {
    if ([Text.Encoding]::ASCII.GetString($Blob, 0, 4) -cne 'FWAN') { return Send-Error $Conn 400 'invalid checkpoint header' }
    if (-not [IO.Directory]::Exists($Server.Dir)) { return Send-Error $Conn 503 'the backup folder is not there' }
    if (-not $Server.Known) { Read-State $Server }
    $Server.Writable = $false
    Write-Whole $Server.File $Blob
    $Server.Writable = $true
    $Server.Bytes = $Blob.Length
    $Server.Backups++
    $Server.Updated = Get-UnixTime
    Write-Whole $Server.Meta ([Text.Encoding]::ASCII.GetBytes((ConvertTo-Json ([ordered]@{ backups = $Server.Backups; updated = $Server.Updated }) -Compress)))
    Write-Host ('{0:yyyy-MM-dd HH:mm:ss}  backup {1}, {2} bytes' -f (Get-Date), $Server.Backups, $Blob.Length)
    Send-Json $Conn 200 ([ordered]@{ ok = $true; bytes = $Blob.Length; updated = $Server.Updated })
}

# Answers once the whole request is there.
function Invoke-Request($Server, $Conn) {
    $data = $Conn.Data.ToArray()
    if (-not $Conn.Head) {
        $text = [Text.Encoding]::GetEncoding(28591).GetString($data)
        $end = $text.IndexOf("`r`n`r`n", [StringComparison]::Ordinal)
        if ($end -lt 0) { if ($data.Length -gt $MaxHead) { Send-Error $Conn 400 'too many headers' }; return }
        $lines = $text.Substring(0, $end) -split "`r`n"
        if ($lines[0] -cnotmatch '^([A-Z]+) (\S+) HTTP/1\.[01]$') { return Send-Error $Conn 400 'bad request' }
        $Conn.Head = @{ Method = $Matches[1]; Path = ($Matches[2] -split '\?')[0].TrimEnd('/'); Start = $end + 4; Length = 0 }
        $expect = $false
        foreach ($line in $lines | Select-Object -Skip 1) {
            if ($line -match '^Content-Length:\s*(\d{1,9})\s*$') { $Conn.Head.Length = [int]$Matches[1] }
            elseif ($line -match '^Expect:\s*100-continue') { $expect = $true }
        }
        if ($Conn.Head.Method -ceq 'PUT' -and $Conn.Head.Path.EndsWith('/checkpoint')) {
            if ($Conn.Head.Length -lt 16 -or $Conn.Head.Length -gt $MaxBytes) { return Send-Error $Conn 400 'invalid checkpoint size' }
            if ($expect) { [void]$Conn.Socket.Send([Text.Encoding]::ASCII.GetBytes("HTTP/1.1 100 Continue`r`n`r`n")) }
        }
    }
    $h = $Conn.Head
    if ($h.Method -ceq 'GET') { return Invoke-Get $Server $Conn $h.Path }
    if ($h.Method -cne 'PUT') { return Send-Error $Conn 405 'GET or PUT only' }
    if (-not $h.Path.EndsWith('/checkpoint')) { return Send-Error $Conn 404 'not found' }
    if ($data.Length - $h.Start -lt $h.Length) { return }
    $blob = New-Object byte[] $h.Length
    [Array]::Copy($data, $h.Start, $blob, 0, $h.Length)
    Invoke-Put $Server $Conn $blob
}

# Takes what has arrived; false once the connection is finished with.
function Step-Connection($Server, $Conn) {
    $chunk = New-Object byte[] 8192
    for ($i = 0; $i -lt 8 -and $Conn.Socket.Poll(0, [Net.Sockets.SelectMode]::SelectRead); $i++) {
        $n = $Conn.Socket.Receive($chunk)
        if ($n -eq 0) { return $false }
        if (-not $Conn.Replied) { $Conn.Data.Write($chunk, 0, $n); Invoke-Request $Server $Conn }
    }
    [DateTime]::UtcNow -lt $Conn.Until
}

function Start-Server([string]$Folder, [int]$Port, [string]$Address) {
    $server = @{ Dir = $Folder; File = (Join-Path $Folder 'checkpoint.fwan'); Meta = (Join-Path $Folder 'meta.json')
        Known = $false; Writable = $false; Bytes = 0; Backups = 0; Updated = 0 }
    Read-State $server
    $listener = New-Object Net.Sockets.TcpListener ([Net.IPAddress]::Parse($Address)), $Port
    $listener.Server.ExclusiveAddressUse = $true
    $listener.Start(16)
    Write-Host "FreeBirdWall stats backup server on port $Port, saving in $Folder"
    $open = New-Object Collections.ArrayList
    try {
        $next = $listener.AcceptSocketAsync()
        while ($true) {
            # Several at a time: a browser that connects and says nothing must not keep the wall waiting.
            $came = $false
            try { $came = $next.Wait($(if ($open.Count) { 10 } else { 500 })) } catch { $next = $listener.AcceptSocketAsync(); Start-Sleep -Milliseconds 100 }
            if ($came) {
                $socket = $next.Result
                $next = $listener.AcceptSocketAsync()
                $socket.SendTimeout = 5000
                if ($open.Count -ge 32) { $socket.Dispose() }
                else { [void]$open.Add(@{ Socket = $socket; Data = (New-Object IO.MemoryStream); Head = $null; Replied = $false; Until = [DateTime]::UtcNow.AddSeconds(10) }) }
            }
            foreach ($conn in @($open)) {
                $more = $false
                try { $more = Step-Connection $server $conn }
                catch {
                    Write-Host ('{0:yyyy-MM-dd HH:mm:ss}  {1}' -f (Get-Date), $_.Exception.Message)
                    if (-not $conn.Replied) { try { Send-Error $conn 500 'could not read or write the backup'; $more = $true } catch { } }
                }
                if (-not $more) { $conn.Socket.Dispose(); $open.Remove($conn) }
            }
        }
    } finally { $listener.Stop() }
}

# ---------------------------------------------------------------- setting up

function Test-Admin {
    $me = New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())
    $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Format-Argument([string]$Text) { '"' + ($Text -replace '(\\+)$', '$1$1') + '"' }        # a last \ would swallow the quote

function Start-AsAdmin([string]$Arguments) {
    Start-Process powershell.exe -Verb RunAs -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File ' + (Format-Argument $PSCommandPath) + ' ' + $Arguments)
}

# ".\" means this window's folder; the one opened with admin rights starts in another.
function Get-FullPath([string]$Path) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path) }

# The local path of a folder on this PC, given as a path or as a share of it.
# The server signs in to nothing, so a folder on another computer is no use.
function Resolve-Folder([string]$Path) {
    if ($Path -match '^\\\\([^\\]+)\\([^\\]+)(\\.*)?$') {
        $name, $share, $rest = $Matches[1], $Matches[2], [string]$Matches[3]
        $mine = @('localhost', '.', $env:COMPUTERNAME) + @([Net.Dns]::GetHostAddresses($env:COMPUTERNAME) | ForEach-Object { $_.IPAddressToString }) + '127.0.0.1'
        if ($mine -notcontains $name -and $mine -notcontains ($name -split '\.')[0]) {
            throw "$Path is on another computer ($name). Run this on $name itself, or choose a folder on this PC."
        }
        $found = Get-SmbShare -Name $share -ErrorAction SilentlyContinue
        if (-not $found -or -not $found.Path) { throw "This PC has no share called $share." }
        $Path = $found.Path.TrimEnd('\') + $rest
    }
    if ($Path -notmatch '^[A-Za-z]:(\\|$)') { $Path = Get-FullPath $Path }
    $Path = $Path.TrimEnd('\')
    # The rights given below reach everything inside: only a folder of its own will do.
    if ($Path -match '^[A-Za-z]:$') { throw "Choose a folder on $Path, not the whole drive." }
    foreach ($system in $env:SystemRoot, $env:ProgramFiles, ${env:ProgramFiles(x86)}) {
        if ($system -and "$Path\".StartsWith("$system\", [StringComparison]::OrdinalIgnoreCase)) { throw "$Path belongs to Windows. Choose a folder of your own." }
    }
    $drive = New-Object IO.DriveInfo ($Path.Substring(0, 1))
    if ($drive.DriveType -eq [IO.DriveType]::Network) { throw "Drive $($drive.Name) is on another computer. Choose a folder on this PC." }
    $Path
}

# The address of the network card that has the router. With a VPN on, the way to
# the internet is the VPN's, and its address means nothing to the wall.
function Select-LanAddress($Cards) {
    $Cards | Where-Object { $_.Type -match 'Ethernet|Wireless80211' -and $_.Gateway -and $_.About -notmatch '\bTAP\b|VPN|Tunnel|WireGuard|Wintun' } |
        ForEach-Object { $_.Address } | Select-Object -First 1
}

function Get-LanAddress {
    $cards = foreach ($card in [Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces()) {
        if ($card.OperationalStatus -ne 'Up') { continue }
        $ip = $card.GetIPProperties()
        @{  Type    = [string]$card.NetworkInterfaceType
            About   = "$($card.Name) $($card.Description)"
            Gateway = @($ip.GatewayAddresses | ForEach-Object { $_.Address.ToString() } | Where-Object { $_ -match '^[1-9][\d.]+$' })
            Address = @($ip.UnicastAddresses | ForEach-Object { $_.Address.ToString() } | Where-Object { $_ -match '^[\d.]+$' }) }
    }
    $found = Select-LanAddress $cards
    if ($found) { $found } else { $env:COMPUTERNAME }
}

function Get-Health([int]$Port) {
    try { Invoke-RestMethod "http://127.0.0.1:$Port/health" -TimeoutSec 3 -UseBasicParsing } catch { $null }
}

function Stop-Server {
    if (Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue) { Stop-ScheduledTask -TaskName $TaskName }
}

function Remove-Rights([string]$Folder) {
    if (Test-Path -LiteralPath $Folder) { $null = & icacls.exe $Folder /remove:g '*S-1-5-19' }
}

function Install-Server([string]$Folder, [int]$Port) {
    $Folder = Resolve-Folder $Folder
    $before = Get-Settings
    Stop-Server
    for ($i = 0; $i -lt 20 -and ($user = Get-NetTCPConnection -State Listen -LocalPort $Port -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 250 }
    if ($user) {
        $who = (Get-Process -Id @($user)[0].OwningProcess -ErrorAction SilentlyContinue).ProcessName
        throw "Port $Port is in use by $who. Close that, or choose another one with -Port."
    }

    [void][IO.Directory]::CreateDirectory($Folder)
    $out = & icacls.exe $Folder /grant '*S-1-5-19:(OI)(CI)M'                # LOCAL SERVICE, in every language
    if ($LASTEXITCODE) { Write-Warning "Could not set the rights on ${Folder}: $out" }
    if ($before -and $before.Dir -ne $Folder) { Remove-Rights $before.Dir }
    if ($before -and $before.Dir -ne $Folder -and -not (Test-Path -LiteralPath (Join-Path $Folder 'checkpoint.fwan'))) {
        foreach ($name in 'checkpoint.fwan', 'meta.json') {                 # a new folder starts with the last backup
            $old = Join-Path $before.Dir $name
            if (Test-Path -LiteralPath $old) { Copy-Item -LiteralPath $old -Destination $Folder }
        }
    }

    [void][IO.Directory]::CreateDirectory($ProgramDir)
    if ($PSCommandPath -ne $Program) { [IO.File]::WriteAllBytes($Program, [IO.File]::ReadAllBytes($PSCommandPath)) }     # without a "from the internet" mark
    [IO.File]::WriteAllText($SettingsFile, (ConvertTo-Json ([ordered]@{ dir = $Folder; port = $Port })))

    # Any network type (Windows often files a home network under "public"), but only the PCs and walls on it.
    Get-NetFirewallRule -Name $RuleName -ErrorAction SilentlyContinue | Remove-NetFirewallRule
    [void](New-NetFirewallRule -Name $RuleName -DisplayName "$Title (stats from the wall)" -Direction Inbound -Protocol TCP -LocalPort $Port -RemoteAddress LocalSubnet -Action Allow)

    $task = @{
        TaskName    = $TaskName
        Description = "Keeps the FreeBirdWall's stats in $Folder"
        Action      = New-ScheduledTaskAction -Execute (Join-Path $PSHOME_51 'powershell.exe') -Argument ('-NoProfile -NonInteractive -ExecutionPolicy Bypass -File ' + (Format-Argument $Program) + ' -Serve')
        Trigger     = New-ScheduledTaskTrigger -AtStartup
        Principal   = New-ScheduledTaskPrincipal -UserId 'S-1-5-19' -LogonType ServiceAccount
        Settings    = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable -RestartCount 10 -RestartInterval (New-TimeSpan -Minutes 1) -ExecutionTimeLimit ([TimeSpan]::Zero)
    }
    [void](Register-ScheduledTask @task -Force)
    Start-ScheduledTask -TaskName $TaskName

    # Without a console window flashing by, where Windows can do that (since 2018).
    $arguments = '-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File ' + (Format-Argument $Program) + ' -Tray'
    $shell = New-Object -ComObject WScript.Shell
    foreach ($path in $Shortcuts) {
        $link = $shell.CreateShortcut($path)
        if ([Environment]::OSVersion.Version.Build -ge 17763) {
            $link.TargetPath = Join-Path $env:SystemRoot 'System32\conhost.exe'
            $link.Arguments = '--headless ' + (Format-Argument (Join-Path $PSHOME_51 'powershell.exe')) + ' ' + $arguments
        } else {
            $link.TargetPath = Join-Path $PSHOME_51 'powershell.exe'
            $link.Arguments = $arguments
            $link.WindowStyle = 7
        }
        $link.Description = 'Status and settings of the FreeBirdWall backup server'
        $link.Save()
    }

    # The icon of the version before, if it is there: one at a time, and this one is newer.
    Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object { $_.CommandLine -and $_.CommandLine.Contains($Program) -and $_.CommandLine.EndsWith('-Tray') } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }

    $health = $null
    for ($i = 0; $i -lt 30 -and -not $health; $i++) { Start-Sleep -Milliseconds 500; $health = Get-Health $Port }
    if (-not $health) { throw "The server did not start. In Task Scheduler, $TaskName shows its last result." }
    if (-not $health.folder) { throw "The server runs but cannot see $Folder." }
    if (-not $health.writable) { throw "The server runs but may not write in $Folder. Choose another folder." }
    Start-Process explorer.exe (Format-Argument $Shortcuts[1])               # by way of the desktop: without these admin rights
    Write-Host ''
    Write-Host "Ready. Backups go to $Folder" -ForegroundColor Green
    Write-Host 'On the wall, under Stats > Persistence & backup, enter:'
    Write-Host ''
    Write-Host "    http://$(Get-LanAddress):$Port" -ForegroundColor Cyan
    Write-Host ''
    Write-Host 'Give this PC a fixed address in your router, so that the wall keeps finding it.'
}

function Uninstall-Server {
    $s = Get-Settings
    if (Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue) {
        Stop-ScheduledTask -TaskName $TaskName
        Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false
    }
    Get-NetFirewallRule -Name $RuleName -ErrorAction SilentlyContinue | Remove-NetFirewallRule
    foreach ($path in $Shortcuts + $SettingsFile + $Program) { if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path } }
    if ((Test-Path -LiteralPath $ProgramDir) -and -not (Get-ChildItem -LiteralPath $ProgramDir -Force)) { Remove-Item -LiteralPath $ProgramDir }
    Write-Host 'The backup server is gone from this PC; its tray icon follows within a few seconds.'
    if ($s) { Remove-Rights $s.Dir }
    if ($s) { Write-Host "Your backups are still in $($s.Dir)" }
}

# ---------------------------------------------------------------- the tray icon

$Bird = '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'

function Get-Age([long]$Seconds) {
    if ($Seconds -lt 90) { 'just now' }
    elseif ($Seconds -lt 5400) { "$([Math]::Round($Seconds / 60)) minutes ago" }
    elseif ($Seconds -lt 129600) { "$([Math]::Round($Seconds / 3600)) hours ago" }
    else { "$([Math]::Round($Seconds / 86400)) days ago" }
}

# What the icon says: a light (green, amber, red) and a line under 64 letters.
function Get-Status($Health, [long]$Now) {
    if (-not $Health) { return @{ Light = 'Red'; Text = 'Not running' } }
    if (-not $Health.folder) { return @{ Light = 'Red'; Text = 'The backup folder is not there' } }
    if (-not $Health.writable) { return @{ Light = 'Red'; Text = 'Cannot write in its folder' } }
    if (-not $Health.has_checkpoint) { return @{ Light = 'Amber'; Text = 'Running, no backup yet' } }
    $age = [Math]::Max(0, $Now - $Health.updated)
    @{ Light = $(if ($age -gt 86400) { 'Amber' } else { 'Green' }); Text = 'Last backup ' + (Get-Age $age) }
}

function New-TrayIcon([string]$Light) {
    $stream = New-Object IO.MemoryStream (, [Convert]::FromBase64String($Bird))
    $picture = New-Object Drawing.Bitmap $stream
    $g = [Drawing.Graphics]::FromImage($picture)
    $g.SmoothingMode = 'AntiAlias'
    $color = switch ($Light) { 'Green' { '#22C55E' } 'Amber' { '#F59E0B' } default { '#EF4444' } }
    $g.FillEllipse([Drawing.Brushes]::White, 15, 15, 17, 17)
    $brush = New-Object Drawing.SolidBrush ([Drawing.ColorTranslator]::FromHtml($color))
    $g.FillEllipse($brush, 17, 17, 13, 13)
    $brush.Dispose(); $g.Dispose()
    $icon = [Drawing.Icon]::FromHandle($picture.GetHicon())
    $picture.Dispose(); $stream.Dispose()
    $icon
}

function Select-Folder([string]$Start) {
    $d = New-Object Windows.Forms.FolderBrowserDialog
    $d.Description = 'Where should the backups of the wall go?'
    if ($Start -and (Test-Path -LiteralPath $Start)) { $d.SelectedPath = $Start }
    $front = New-Object Windows.Forms.Form -Property @{ TopMost = $true }     # or it opens behind other windows
    try { if ($d.ShowDialog($front) -eq 'OK') { $d.SelectedPath } } finally { $front.Dispose(); $d.Dispose() }
}

function Show-Tray {
    $first = $false
    $one = New-Object Threading.Mutex $true, 'Local\FreeBirdWallStatsTray', ([ref]$first)
    if (-not $first) { return }
    [Windows.Forms.Application]::EnableVisualStyles()
    $script:Icons = @{ Green = (New-TrayIcon 'Green'); Amber = (New-TrayIcon 'Amber'); Red = (New-TrayIcon 'Red') }
    $script:Web = New-Object Net.Http.HttpClient -Property @{ Timeout = [TimeSpan]::FromSeconds(5) }
    $script:Ask = $null                 # the question on its way: the menu must never wait for the server
    $script:AskAt = [DateTime]::MinValue
    $script:Running = $null
    $script:Tip = New-Object Windows.Forms.NotifyIcon -Property @{ Icon = $script:Icons.Amber; Text = $Title }
    $script:Menu = New-Object Windows.Forms.ContextMenuStrip

    $script:Line = $script:Menu.Items.Add('Looking...')
    $script:Line.Enabled = $false
    $script:Where = $script:Menu.Items.Add('Address')
    $script:Where.ToolTipText = 'Copies the address to enter on the wall, under Stats > Persistence & backup'
    $script:Where.add_Click({ [Windows.Forms.Clipboard]::SetText("http://$(Get-LanAddress):$($script:Set.Port)"); $script:Tip.ShowBalloonTip(4000, 'Address copied', 'Enter it on the wall, under Stats > Persistence & backup.', 'Info') })
    $script:Menu.Items.Add('Open the backup folder').add_Click({ Start-Process explorer.exe (Format-Argument $script:Set.Dir) })
    [void]$script:Menu.Items.Add('-')
    $script:Switch = $script:Menu.Items.Add('Stop')
    $script:Switch.add_Click({
            $verb = if ($script:Running) { 'Stop' } else { 'Start' }
            Invoke-Asked { Start-Process powershell.exe -Verb RunAs -WindowStyle Hidden -ArgumentList "-NoProfile -Command $verb-ScheduledTask -TaskName $TaskName" }
        })
    $script:Menu.Items.Add('Change the folder...').add_Click({
            $to = Select-Folder $script:Set.Dir
            if ($to -and $to -ne $script:Set.Dir) { Invoke-Asked { Start-AsAdmin "-Install -Wait -Port $($script:Set.Port) -Dir $(Format-Argument $to)" } }
        })
    $script:Menu.Items.Add('Uninstall...').add_Click({
            $yes = [Windows.Forms.MessageBox]::Show("Remove the backup server from this PC?`n`nYour backups stay in $($script:Set.Dir).", $Title, 'YesNo', 'Question', 'Button2')
            if ($yes -eq 'Yes') { Invoke-Asked { Start-AsAdmin '-Uninstall -Wait' } }
        })
    [void]$script:Menu.Items.Add('-')
    $script:Menu.Items.Add('Hide this icon').add_Click({ [Windows.Forms.Application]::Exit() })
    $script:Menu.add_Opening({ $script:AskAt = [DateTime]::MinValue; $script:Where.Text = "Copy the address (http://$(Get-LanAddress):$($script:Set.Port))" })
    $script:Tip.ContextMenuStrip = $script:Menu
    $script:Show = [Windows.Forms.NotifyIcon].GetMethod('ShowContextMenu', [Reflection.BindingFlags]'Instance, NonPublic')
    $script:Tip.add_MouseClick({ if ($_.Button -eq 'Left') { [void]$script:Show.Invoke($script:Tip, $null) } })      # as a right click

    $timer = New-Object Windows.Forms.Timer -Property @{ Interval = 500 }
    $timer.add_Tick({ Update-Tray })
    $timer.Start()
    Update-Tray
    $script:Tip.Visible = $true
    try { [Windows.Forms.Application]::Run() }
    finally { $script:Tip.Visible = $false; $script:Tip.Dispose(); $one.ReleaseMutex() }
}

# Runs what Windows asks permission for; "No" there is an answer, not an error.
function Invoke-Asked([scriptblock]$Do) {
    try { & $Do } catch [ComponentModel.Win32Exception] { } catch [InvalidOperationException] { }
    $script:AskAt = [DateTime]::UtcNow.AddSeconds(2)
}

function Update-Tray {
    if (-not $script:Ask) {
        if ([DateTime]::UtcNow -lt $script:AskAt) { return }
        $script:Set = Get-Settings
        if (-not $script:Set) { [Windows.Forms.Application]::Exit(); return }                   # uninstalled
        $script:Ask = $script:Web.GetStringAsync("http://127.0.0.1:$($script:Set.Port)/health")
        return
    }
    if (-not $script:Ask.IsCompleted) { return }
    $health = $null
    try { $health = $script:Ask.Result | ConvertFrom-Json } catch { }
    $script:Ask = $null
    $script:AskAt = [DateTime]::UtcNow.AddSeconds(15)
    $status = Get-Status $health (Get-UnixTime)
    $script:Tip.Icon = $script:Icons[$status.Light]
    $script:Tip.Text = "${Title}: $($status.Text)"
    $script:Line.Text = $status.Text
    $script:Switch.Text = if ($health) { 'Stop until Windows restarts' } else { 'Start' }
    if ($script:Running -and -not $health) { $script:Tip.ShowBalloonTip(5000, $Title, 'The backup server has stopped.', 'Warning') }
    $script:Running = [bool]$health
}

# ---------------------------------------------------------------- what to do

$PSHOME_51 = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0'
if ($MyInvocation.InvocationName -eq '.') { return }        # only the functions, for the tests

if ($Dir) { $Dir = Get-FullPath $Dir }
if ($Serve) {
    if ($Dir) {
        [void][IO.Directory]::CreateDirectory($Dir)
    } else {
        $s = Get-Settings
        if (-not $s) { throw 'Say where the backups go: -Serve -Dir <folder>' }
        $Dir, $Port = $s.Dir, $s.Port
    }
    Start-Server $Dir $Port $Address
    return
}

if ($Tray -or -not ($Install -or $Uninstall)) { Add-Type -AssemblyName System.Windows.Forms, System.Drawing, System.Net.Http }
if (-not ($Install -or $Uninstall -or $Tray)) {
    if (Get-Settings) { $Tray = $true }
    else {
        if (-not $Dir) { $Dir = Select-Folder $PSScriptRoot }
        if (-not $Dir) { return }
        $Install = $true
        $Wait = $true
    }
}
if ($Tray) { Show-Tray; return }

if ($Install -and -not $Dir) { throw 'Say where the backups go: -Install -Dir <folder>' }
if (-not (Test-Admin)) {
    Write-Host 'Windows asks for permission in another window.'
    if ($Uninstall) { Start-AsAdmin '-Uninstall -Wait' }
    else { Start-AsAdmin "-Install -Wait -Port $Port -Dir $(Format-Argument $Dir)" }
    return
}
try { if ($Uninstall) { Uninstall-Server } else { Install-Server $Dir $Port } }
catch { Write-Host $_.Exception.Message -ForegroundColor Red; $failed = $true }
if ($Wait) { Write-Host ''; [void](Read-Host 'Press Enter to close') }
if (Test-Path Variable:failed) { exit 1 }
