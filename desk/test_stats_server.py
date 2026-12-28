"""The backup servers: stats_server.py and, on Windows, stats_server.ps1 give the
wall the same answers and keep the same files.

    py desk/test_stats_server.py
"""
import json
import shutil
import socket
import subprocess
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path

import stats_server

SCRIPT = Path(__file__).with_name('stats_server.ps1')
POWERSHELL = shutil.which('powershell')         # the one that comes with Windows


def checkpoint(size=80, fill=7):
    return b'FWAN' + bytes([fill]) * (size - 4)


class Server:
    """What both servers must do; the wall relies on it."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name) / 'stats'
        self.dir.mkdir()
        self.start()

    def tearDown(self):
        self.stop()
        self.tmp.cleanup()

    def ask(self, method, path, data=None):
        """(status, body); an error status is an answer too."""
        req = urllib.request.Request(f'http://127.0.0.1:{self.port}{path}', data=data, method=method)
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                return r.status, r.read()
        except urllib.error.HTTPError as e:
            with e:
                return e.code, e.read()

    def health(self):
        code, body = self.ask('GET', '/health')
        self.assertEqual(code, 200)
        return json.loads(body)

    def raw(self, *parts, pause=0.05):
        """Sends the parts one by one and returns everything that comes back."""
        with socket.create_connection(('127.0.0.1', self.port), timeout=10) as s:
            for part in parts:
                s.sendall(part)
                time.sleep(pause)
            got = b''
            while True:
                more = s.recv(65536)
                if not more:
                    return got
                got += more

    def test_round_trip(self):
        h = self.health()
        self.assertTrue(h['ok'])
        self.assertFalse(h['has_checkpoint'])
        self.assertEqual(self.ask('GET', '/checkpoint')[0], 404)        # the wall may start a history here

        blob = b'FWAN' + bytes(range(256)) * 60                         # every byte value, about the real size
        code, body = self.ask('PUT', '/checkpoint', blob)
        self.assertEqual(code, 200)
        res = json.loads(body)
        self.assertTrue(res['ok'])
        self.assertEqual(res['bytes'], len(blob))
        self.assertLess(abs(res['updated'] - time.time()), 5)
        self.assertEqual(self.ask('GET', '/checkpoint'), (200, blob))
        self.assertEqual(self.ask('GET', '/some/base/checkpoint?x=1'), (200, blob))

        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 200)      # a shorter one replaces it whole
        self.assertEqual(self.ask('GET', '/checkpoint'), (200, checkpoint()))
        h = self.health()
        self.assertEqual((h['has_checkpoint'], h['bytes'], h['backups']), (True, 80, 2))
        self.assertEqual(sorted(p.name for p in self.dir.iterdir()), ['checkpoint.fwan', 'meta.json'])

    def test_refused(self):
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 200)
        for path, data, want in (('/checkpoint', b'BAD!' + bytes(32), 400), ('/checkpoint', b'fwan' + bytes(32), 400),
                                 ('/checkpoint', b'FWAN' + bytes(11), 400), ('/checkpoint', b'', 400),
                                 ('/checkpoint', checkpoint(16385), 400), ('/other', checkpoint(), 404)):
            self.assertEqual(self.ask('PUT', path, data)[0], want, (path, len(data)))
        self.assertEqual(self.ask('GET', '/other')[0], 404)
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint(16384, 9))[0], 200)       # the largest allowed
        self.assertEqual(self.ask('GET', '/checkpoint'), (200, checkpoint(16384, 9)))
        self.assertEqual(self.health()['backups'], 2)

    def test_arrives_in_pieces(self):
        blob = checkpoint(3000)
        got = self.raw(b'PUT /check', b'point HTTP/1.1\r\nHost: x\r\ncontent-length:', b' 3000\r\n\r', b'\n' + blob[:10], blob[10:1500], blob[1500:])
        self.assertIn(b' 200 ', got.split(b'\r\n')[0])
        self.assertEqual(self.ask('GET', '/checkpoint'), (200, blob))

    def test_cut_short(self):
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 200)
        with socket.create_connection(('127.0.0.1', self.port), timeout=10) as s:
            s.sendall(b'PUT /checkpoint HTTP/1.1\r\nContent-Length: 3000\r\n\r\n' + checkpoint(1500, 9))
        time.sleep(0.2)
        self.assertEqual(self.ask('GET', '/checkpoint'), (200, checkpoint()))

    def test_silent_client_blocks_nobody(self):
        with socket.create_connection(('127.0.0.1', self.port)), socket.create_connection(('127.0.0.1', self.port)):
            begin = time.monotonic()
            self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 200)
            self.assertLess(time.monotonic() - begin, 2)

    def test_restart_keeps_the_backup(self):
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 200)
        before = self.health()
        self.stop()
        self.start()
        self.assertEqual(self.health(), before)
        self.assertEqual(self.ask('GET', '/checkpoint'), (200, checkpoint()))


class PythonServerTest(Server, unittest.TestCase):
    def start(self):
        handler = stats_server.make_handler(self.dir)
        handler.log_message = lambda *a: None
        self.srv = ThreadingHTTPServer(('127.0.0.1', 0), handler)
        self.srv.handle_error = lambda *a: None         # a client that hangs up is part of the tests
        self.port = self.srv.server_address[1]
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def stop(self):
        self.srv.shutdown()
        self.srv.server_close()


@unittest.skipUnless(POWERSHELL, 'needs Windows PowerShell')
class PowerShellServerTest(Server, unittest.TestCase):
    def start(self):
        with socket.socket() as s:
            s.bind(('127.0.0.1', 0))
            self.port = s.getsockname()[1]
        self.proc = subprocess.Popen(
            [POWERSHELL, '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', str(SCRIPT), '-Serve',
             '-Address', '127.0.0.1', '-Port', str(self.port), '-Dir', '.\\' + self.dir.name], cwd=self.dir.parent,
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        until = time.monotonic() + 30
        while True:
            try:
                socket.create_connection(('127.0.0.1', self.port), timeout=1).close()
                return
            except OSError:
                if self.proc.poll() is not None or time.monotonic() > until:
                    raise
                time.sleep(0.1)

    def stop(self):
        self.proc.kill()
        self.proc.wait()

    def test_missing_folder_is_not_an_empty_one(self):
        """A drive that is not ready after a power cut: "none saved" would let the wall start over."""
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 200)
        away = self.dir.with_name('away')
        self.dir.rename(away)
        self.assertEqual(self.ask('GET', '/checkpoint')[0], 503)
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint(80, 9))[0], 503)
        away.rename(self.dir)
        self.assertEqual(self.ask('GET', '/checkpoint'), (200, checkpoint()))

    def test_locked_file_is_not_a_missing_one(self):
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 200)
        lock = subprocess.Popen([POWERSHELL, '-NoProfile', '-Command',
                                 f"$f=[IO.File]::Open('{self.dir / 'checkpoint.fwan'}','Open','ReadWrite','None');'locked';[void][Console]::ReadLine()"],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.assertEqual(lock.stdout.readline().strip(), b'locked')
        self.assertEqual(self.ask('GET', '/checkpoint')[0], 500)
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint(80, 9))[0], 500)
        lock.communicate(b'\n')
        self.assertEqual(self.ask('GET', '/checkpoint'), (200, checkpoint()))
        self.assertEqual(self.health()['backups'], 1)

    def test_says_when_it_cannot_write(self):
        self.assertTrue(self.health()['writable'])
        deny = ['icacls', str(self.dir), '/deny', '*S-1-1-0:(WD)']
        subprocess.run(deny, check=True, stdout=subprocess.DEVNULL)
        try:
            self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 500)
            self.assertFalse(self.health()['writable'])
            self.stop()
            self.start()
            self.assertFalse(self.health()['writable'])
        finally:
            subprocess.run(deny[:2] + ['/remove:d', '*S-1-1-0'], check=True, stdout=subprocess.DEVNULL)
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 200)
        self.assertTrue(self.health()['writable'])

    def test_odd_requests(self):
        self.assertIn(b' 400 ', self.raw(b'hello\r\n\r\n').split(b'\r\n')[0])
        self.assertIn(b' 400 ', self.raw(b'GET / HTTP/1.1\r\nX: ' + b'a' * 9000).split(b'\r\n')[0])
        self.assertEqual(self.ask('DELETE', '/checkpoint')[0], 405)
        got = self.raw(b'PUT /checkpoint HTTP/1.1\r\nContent-Length: 80\r\nExpect: 100-continue\r\n\r\n', checkpoint(), pause=0.3)
        self.assertTrue(got.startswith(b'HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\n'), got[:60])
        self.assertNotIn(b'Access-Control', got)        # no web page may read or replace the stats

    def test_same_files_as_the_python_server(self):
        self.assertEqual(self.ask('PUT', '/checkpoint', checkpoint())[0], 200)
        other = PythonServerTest()
        other.dir = self.dir
        other.start()
        try:
            mine, theirs = self.health(), other.health()
            self.assertEqual(theirs, {k: mine[k] for k in theirs})
            self.assertEqual(other.ask('GET', '/checkpoint'), (200, checkpoint()))
        finally:
            other.stop()



# Setting up needs an administrator. Here the task, the firewall rule and the
# shares are stand-ins that write down what they were asked; the task's command
# is really run (on 127.0.0.1), and the files and shortcuts are real.
INSTALL = r"""
param([string]$Script, [string]$Root, [int]$At)
Import-Module ScheduledTasks, NetSecurity, SmbShare        # first: loaded later, they would replace the stand-ins
$env:ProgramFiles = "$Root\Programs"
. $Script
$Shortcuts = "$Root\startup.lnk", "$Root\menu.lnk"
$said = New-Object Collections.ArrayList; $script:task = $null; $script:server = $null; $script:rule = $null
function Get-SmbShare($Name, $ErrorAction) { if ($Name -eq 'Media') { [pscustomobject]@{ Path = "$Root\media" } } }
function Get-ScheduledTask($TaskName, $ErrorAction) { $script:task }
function Register-ScheduledTask($TaskName, $Description, $Action, $Trigger, $Principal, $Settings, [switch]$Force) {
    $script:task = [pscustomobject]@{ Name = $TaskName; Action = $Action; Trigger = $Trigger; Principal = $Principal; Settings = $Settings } }
function Unregister-ScheduledTask($TaskName, $Confirm) { $script:task = $null }
function Start-ScheduledTask($TaskName) {
    $script:server = Microsoft.PowerShell.Management\Start-Process $script:task.Action.Execute ($script:task.Action.Arguments + ' -Address 127.0.0.1') -PassThru -WindowStyle Hidden }
function Stop-ScheduledTask($TaskName) { if ($script:server) { if (-not $script:server.HasExited) { $script:server.Kill(); $script:server.WaitForExit() }; $script:server = $null } }
function New-NetFirewallRule($Name, $DisplayName, $Direction, $Protocol, $LocalPort, $RemoteAddress, $Action) { $script:rule = "$Direction $Protocol $LocalPort $RemoteAddress $Action" }
function Get-NetFirewallRule($Name, $ErrorAction) { $script:rule }
function Remove-NetFirewallRule { process { $script:rule = $null } }
function Start-Process($FilePath, $ArgumentList) { [void]$said.Add("opened $FilePath $ArgumentList") }
function Write-Host($Object, $ForegroundColor) { [void]$said.Add([string]$Object) }
function Attempt([scriptblock]$Do) { try { & $Do; '' } catch { $_.Exception.Message } }
$out = [ordered]@{}
try {
    $out.elsewhere = Attempt { Install-Server '\\othernas\Media\stats' $At }
    $out.noshare = Attempt { Install-Server "\\$env:COMPUTERNAME\Nothing\stats" $At }
    $out.drive = Attempt { Install-Server 'C:\' $At }
    $out.windows = Attempt { Install-Server 'c:\windows\System32\' $At }
    $out.untouched = -not (Test-Path $env:ProgramFiles)
    $busy = New-Object Net.Sockets.TcpListener ([Net.IPAddress]::Loopback), $At; $busy.Start()
    $out.busy = Attempt { Install-Server "\\$env:COMPUTERNAME\Media\stats" $At }
    $busy.Stop()

    $out.install = Attempt { Install-Server "\\$env:COMPUTERNAME\Media\stats" $At }
    $out.settings = Get-Settings
    $out.copied = (Get-FileHash $Program).Hash -eq (Get-FileHash $Script).Hash
    $out.action = "$($script:task.Action.Execute) $($script:task.Action.Arguments)"
    $sid = [Security.Principal.SecurityIdentifier]
    $out.user = (New-Object Security.Principal.NTAccount $script:task.Principal.UserId).Translate($sid).Value
    $out.limit = $script:task.Settings.ExecutionTimeLimit
    $out.trigger = $script:task.Trigger.CimClass.CimClassName
    $out.rule = $script:rule
    $out.rights = @((Get-Acl "$Root\media\stats").GetAccessRules($true, $false, $sid) | ForEach-Object { "$($_.IdentityReference) $($_.FileSystemRights) $($_.InheritanceFlags)" })
    $shell = New-Object -ComObject WScript.Shell
    $rights = { param($f) [bool]((Get-Acl $f).GetAccessRules($true, $false, $sid) | Where-Object { "$($_.IdentityReference)" -eq 'S-1-5-19' }) }
    $out.links = @($Shortcuts | ForEach-Object { $l = $shell.CreateShortcut($_); "$($l.TargetPath) $($l.Arguments)" })
    $out.said = @($said)

    $blob = [Text.Encoding]::ASCII.GetBytes('FWAN' + 'x' * 60)
    [void](Invoke-RestMethod "http://127.0.0.1:$At/checkpoint" -Method Put -Body $blob -UseBasicParsing)
    $out.move = Attempt { Install-Server "$Root\new place\" $At }
    $out.moved = Get-Health $At
    $out.rightsmoved = (& $rights "$Root\new place") -and -not (& $rights "$Root\media\stats")
    $said.Clear()
    $out.uninstall = Attempt { Uninstall-Server }
    $out.left = @(Get-ChildItem $Root -Recurse -File | ForEach-Object { $_.FullName.Substring($Root.Length + 1) } | Sort-Object)
    $out.rightsleft = & $rights "$Root\new place"
    $out.programs = Test-Path $ProgramDir
    $out.gone = -not $script:task -and -not $script:rule -and -not $script:server
    $out.goodbye = $said -join ' '
} finally { Stop-ScheduledTask $TaskName }
ConvertTo-Json $out -Depth 4 -Compress
"""


@unittest.skipUnless(POWERSHELL, 'needs Windows PowerShell')
class PowerShellInstallTest(unittest.TestCase):
    def test_address_for_the_wall_is_not_the_vpn(self):
        def card(kind, about, address, *gateway):
            return "@{Type='%s';About='%s';Address=@('%s');Gateway=@(%s)}" % (kind, about, address, ','.join(f"'{g}'" for g in gateway))
        home = card('Ethernet', 'Ethernet Realtek PCIe GbE Family Controller', '10.0.1.76', '10.0.1.1')
        wifi = card('Wireless80211', 'Wi-Fi Intel(R) Wi-Fi 6 AX201', '192.168.1.9', '192.168.1.1')
        vpns = [card('53', 'NordLynx NordLynx Tunnel', '10.5.0.2'), card('53', 'NordLynx NordLynx Tunnel', '10.5.0.2', '10.5.0.1'),
                card('Ethernet', 'Local Area Connection TAP-NordVPN Windows Adapter V9', '10.8.0.5', '10.8.0.1'),
                card('Ethernet', 'vEthernet (WSL) Hyper-V Virtual Ethernet Adapter', '172.22.64.1')]
        asks = [[v, home] for v in vpns] + [[wifi, vpns[0]], vpns]
        code = f". '{SCRIPT}'; " + '; '.join('"[$(Select-LanAddress @(%s))]"' % ','.join(a) for a in asks) + '; Get-LanAddress'
        r = subprocess.run([POWERSHELL, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command', code], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.stderr, '')
        *got, mine = r.stdout.split()
        self.assertEqual(got, ['[10.0.1.76]'] * 4 + ['[192.168.1.9]', '[]'])
        self.assertTrue(mine)

    def test_install_move_uninstall(self):
        with tempfile.TemporaryDirectory() as tmp, socket.socket() as s:
            root = Path(tmp).resolve()
            s.bind(('127.0.0.1', 0))
            port = s.getsockname()[1]
            s.close()
            (root / 'media').mkdir()
            harness = root / 'harness.ps1'
            harness.write_text(INSTALL, encoding='ascii')
            r = subprocess.run([POWERSHELL, '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', str(harness),
                                '-Script', str(SCRIPT), '-Root', str(root), '-At', str(port)], capture_output=True, text=True, timeout=120)
            self.assertEqual((r.returncode, r.stderr), (0, ''))
            o = json.loads(r.stdout)

            self.assertIn('on another computer (othernas)', o['elsewhere'])
            self.assertIn('no share called Nothing', o['noshare'])
            self.assertIn('not the whole drive', o['drive'])
            self.assertIn('belongs to Windows', o['windows'])
            self.assertTrue(o['untouched'])
            self.assertIn(f'Port {port} is in use by powershell', o['busy'])

            self.assertEqual(o['install'], '')
            stats = root / 'media' / 'stats'
            self.assertEqual(o['settings'], {'Dir': str(stats), 'Port': port})
            program = root / 'Programs' / 'FreeBirdWall' / 'stats_server.ps1'
            self.assertTrue(o['copied'])
            self.assertTrue(o['action'].endswith(f'powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "{program}" -Serve'), o['action'])
            self.assertEqual((o['user'], o['limit'], o['trigger']), ('S-1-5-19', 'PT0S', 'MSFT_TaskBootTrigger'))
            self.assertEqual(o['rule'], f'Inbound TCP {port} LocalSubnet Allow')
            self.assertIn('S-1-5-19 Modify, Synchronize ContainerInherit, ObjectInherit', o['rights'])
            for link in o['links']:
                self.assertTrue(link.endswith(f'-File "{program}" -Tray'), link)
            self.assertRegex(' '.join(o['said']), rf'http://\d+\.\d+\.\d+\.\d+:{port}\b')
            self.assertIn(f'opened explorer.exe "{root}\\menu.lnk"', o['said'])

            self.assertEqual(o['move'], '')
            self.assertEqual((o['moved']['has_checkpoint'], o['moved']['backups']), (True, 1))      # the last backup came along
            self.assertEqual((o['rightsmoved'], o['rightsleft']), (True, False))
            self.assertEqual((o['uninstall'], o['gone'], o['programs']), ('', True, False))
            self.assertEqual(sorted(o['left']), sorted(['harness.ps1', r'media\stats\checkpoint.fwan', r'media\stats\meta.json',
                                                        r'new place\checkpoint.fwan', r'new place\meta.json']))
            self.assertIn('Your backups are still in', o['goodbye'])


if __name__ == '__main__':
    unittest.main()
