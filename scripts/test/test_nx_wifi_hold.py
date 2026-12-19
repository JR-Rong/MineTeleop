"""Offline-only. The test copy replaces all privileged paths and shortens the lease."""
import configparser
import os
from pathlib import Path
import select
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parents[2] / "deployments" / "nx-wifi"
SCRIPT = HERE / 'nx-wifi-hold.sh'


@unittest.skipUnless(os.name == "posix" and Path("/usr/bin/timeout").exists(), "requires Bash and timeout")
class HoldTest(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.dir = Path(td.name)
        self.state = self.dir / 'power'
        self.state.write_text('on\n')
        (self.dir / 'bad-init').write_text('touch injected\n')
        (self.dir / 'iw').write_text(r"""#!/bin/bash
[[ $1 == dev && $2 == wlP1p1s0 && $4 == power_save ]] || exit 40
printf '%s\n' "$*" >> calls
mode=
if [[ -e mode ]]; then read -r mode < mode; fi
case "$3" in
  get)
    read -r power < power
    printf 'Power save: %s\n' "$power"
    [[ $mode != bad-get ]] ;;
  set)
    [[ $mode != "fail-$5" ]] || exit 42
    [[ $mode == "ignore-$5" ]] || printf '%s\n' "$5" > power
    [[ $mode != "partial-$5" ]] ;;
  *) exit 43 ;;
esac
""")
        (self.dir / 'iw').chmod(0o700)
        # Darwin has no flock(1). Use the same inherited fd and kernel flock operation.
        (self.dir / 'flock.py').write_text("""import fcntl, sys
assert sys.argv[1:] == ['-n', '9']
try: fcntl.flock(9, fcntl.LOCK_EX | fcntl.LOCK_NB)
except BlockingIOError: sys.exit(1)
""")
        (self.dir / 'logger').write_text('#!/bin/bash\nprintf "%s\\n" "$*" >> syslog\n')
        (self.dir / 'logger').chmod(0o700)
        script = SCRIPT.read_text()
        for src, dst in {
            '(( EUID == 0 ))': 'true', 'lease=35': 'lease=2',
            '/usr/sbin/iw': './iw', '/usr/bin/logger': './logger',
            '@IFACE@': 'wlP1p1s0',
            '/usr/bin/flock': '/usr/bin/flock' if Path('/usr/bin/flock').is_file()
                              else f'{shlex.quote(sys.executable)} flock.py',
        }.items():
            self.assertEqual(script.count(src), 1)
            script = script.replace(src, dst)
        self.assertNotIn('/usr/sbin/iw', script)
        (self.dir / 'hold.sh').write_text(script)

    def start(self, first=b'hold\n', ready=True):
        env = dict(os.environ, BASH_ENV='bad-init', iface='bogus')
        p = subprocess.Popen(['/bin/bash', '-p', 'hold.sh', 'bogus'], cwd=self.dir, env=env,
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        def stop():
            if p.poll() is None:
                p.kill()
            p.communicate(timeout=5)
        self.addCleanup(stop)
        if first:
            p.stdin.write(first)
            p.stdin.flush()
        if ready:
            self.assertTrue(select.select([p.stdout], [], [], 4)[0])
            self.assertEqual(p.stdout.readline(), b'ready\n')
            self.assertEqual(self.state.read_text(), 'off\n')
        return p

    def finish(self, p, code, state='on', payload=b''):
        out, err = p.communicate(payload, timeout=6)
        self.assertEqual((p.returncode, out), (code, b''), err)
        self.assertEqual(self.state.read_text().strip(), state)
        self.assertFalse((self.dir / 'injected').exists())
        return err

    def test_eof_and_multiple_heartbeats(self):
        p = self.start()
        self.finish(p, 0, payload=b'hold\nhold\n')
        self.assertEqual((self.dir / 'calls').read_text().count('set power_save'), 2)

    def test_already_off_and_drift(self):
        self.state.write_text('off\n')
        p = self.start()
        self.assertNotIn('set power_save', (self.dir / 'calls').read_text())
        self.state.write_text('on\n')
        self.finish(p, 0, 'off', b'hold\n')
        self.assertNotIn('set power_save on', (self.dir / 'calls').read_text())

    def test_invalid_or_no_first_message(self):
        for msg in (b'', b'hold', b'hold\r\n', b'h\x00old\n', b'hold; touch injected\n', b'\n'):
            self.finish(self.start(msg, False), 65 if msg else 0)
        self.assertFalse((self.dir / 'calls').exists())

    def test_illegal_input_restores(self):
        p = self.start()
        p.stdin.write(b'\n')
        p.stdin.flush()
        self.assertEqual(p.wait(timeout=1), 65)
        self.finish(p, 65)

    def test_lock_contention(self):
        first = self.start()
        self.finish(self.start(ready=False), 75, 'off')
        self.finish(first, 0)
        self.finish(self.start(), 0)

    def run_socket(self):
        client, server = socket.socketpair()
        self.addCleanup(client.close)
        client.settimeout(4)
        with server:
            p = subprocess.Popen(['/bin/bash', '-p', 'hold.sh'], cwd=self.dir,
                                 stdin=server, stdout=server, stderr=subprocess.PIPE)
        def stop():
            if p.poll() is None:
                p.kill()
            p.communicate(timeout=5)
        self.addCleanup(stop)
        return p, client

    def test_socket_ready_only_once_and_half_close(self):
        p, client = self.run_socket()
        client.sendall(b'hold\nhold\nhold\n')
        self.assertEqual(client.recv(6, socket.MSG_WAITALL), b'ready\n')
        self.assertEqual(self.state.read_text(), 'off\n')
        client.shutdown(socket.SHUT_WR)
        self.assertEqual(client.recv(128), b'')
        self.assertEqual(p.wait(timeout=5), 0)
        self.assertEqual(self.state.read_text(), 'on\n')

    def test_socket_peer_closed_before_ready(self):
        p, client = self.run_socket()
        client.sendall(b'hold\n')
        client.close()
        self.assertIn(p.wait(timeout=5), (141, 74))
        self.assertEqual(self.state.read_text(), 'on\n')
        self.assertEqual((self.dir / 'calls').read_text().count('set power_save'), 2)

    def test_socket_closed_with_unread_ready(self):
        # NxWifiLease sends heartbeats without waiting for the helper.
        p, client = self.run_socket()
        client.sendall(b'hold\n')
        self.assertTrue(select.select([client], [], [], 4)[0])
        self.assertEqual(self.state.read_text(), 'off\n')
        client.close()
        self.assertEqual(p.wait(timeout=5), 0)
        self.assertEqual(self.state.read_text(), 'on\n')

    def test_hup_term(self):
        for sig in (signal.SIGHUP, signal.SIGTERM):
            p = self.start()
            p.send_signal(sig)
            self.assertEqual(p.wait(timeout=4), 128 + sig)
            self.finish(p, 128 + sig)

    def test_timeout(self):
        p = self.start()
        self.assertEqual(p.wait(timeout=5), 75)
        self.assertIn(b'timed out', self.finish(p, 75))

    def test_bad_read_and_partial_set(self):
        for mode in ('bad-get', 'ignore-off', 'partial-off', 'fail-off'):
            (self.dir / 'mode').write_text(mode + '\n')
            self.finish(self.start(ready=False), 69)

    def test_failed_restore_is_reported(self):
        for mode in ('fail-on', 'ignore-on'):
            self.state.write_text('on\n')
            p = self.start()
            (self.dir / 'mode').write_text(mode + '\n')
            self.assertIn(b'failed to restore', self.finish(p, 74, 'off'))
            self.assertIn('daemon.err', (self.dir / 'syslog').read_text())
            (self.dir / 'mode').unlink()


@unittest.skipUnless(os.name == 'posix', 'requires Bash')
class InstallTest(unittest.TestCase):
    name = 'mine-teleop-nx-wifi'
    args = ('Mine_NX-1', 'wlP1p1s0', 'teleop')

    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.root = Path(td.name)
        self.units = self.root / 'run/systemd/system'
        self.permanent = self.root / 'etc/systemd/system'
        self.helper = self.root / 'run' / (self.name + '-hold')
        self.log = self.root / 'commands'
        for source in HERE.glob('mine-teleop-*'):
            shutil.copy(source, self.root)
        shutil.copy(SCRIPT, self.root)
        source = (HERE / 'install.sh').read_text()
        for prefix in ('/run/', '/etc/systemd/', '/usr/local'):
            self.assertIn(prefix, source)
            source = source.replace(prefix, str(self.root) + prefix)
        source = source.replace('(( EUID == 0 ))', 'true')
        source = source.replace('[[ -x /usr/bin/flock && -x /usr/bin/logger ]]', 'true')
        source = source.replace('/usr/bin/timeout -k 1 3 /usr/sbin/iw', 'fake_iw')
        self.assertNotIn('/usr/sbin/iw', source)
        # No service manager, privilege or actual interface is used by this fixture.
        stubs = r"""
id() { [[ $* == '-u -- teleop' ]]; }
stat() { if [[ -e writable ]]; then echo 775; else echo 755; fi; }
fake_iw() {
    [[ $* == 'dev wlP1p1s0 get power_save' ]] || return 1
    echo 'Power save: on'
}
ln() { [[ $1 == -T && $2 == -- ]] && command ln "$3" "$4"; }
systemd-analyze() {
    case "$1" in
        unit-paths) printf '%s\n' "$PWD/run/systemd/system" "$PWD/etc/systemd/system" ;;
        verify) [[ -f $2 && -f $3 && ! -e fail-verify ]] ;;
        *) return 1 ;;
    esac
}
systemctl() { echo "$*" >> commands; [[ ! -e fail-$1 ]]; }
"""
        (self.root / 'install.sh').write_text(stubs + source)

    def install(self, *args, temporary=True, success=True):
        command = ['/bin/bash', '-p', 'install.sh']
        if temporary:
            command.append('--temporary')
        result = subprocess.run(command + list(args or self.args), cwd=self.root,
                                capture_output=True, timeout=5)
        self.assertEqual(result.returncode == 0, success, result.stderr)
        return result

    def test_temporary_install(self):
        self.install()
        self.assertEqual(self.log.read_text().splitlines(), ['daemon-reload', 'start ' + self.name + '.socket'])
        self.assertFalse(self.permanent.exists())
        self.assertFalse((self.root / 'usr').exists())
        self.assertIn('readonly iface=wlP1p1s0 lease=35', self.helper.read_text())
        self.assertEqual(self.helper.stat().st_mode & 0o777, 0o700)
        config = configparser.ConfigParser(interpolation=None)
        config.read(self.units.glob('*'))
        stream = config['Socket']
        self.assertEqual(stream['ListenStream'], '/run/mine-teleop-nx-wifi/Mine_NX-1.sock')
        self.assertEqual(stream['SocketUser'], 'teleop')
        self.assertEqual(stream['SocketMode'], '0600')
        self.assertEqual(stream['DirectoryMode'], '0711')
        self.assertTrue(stream.getboolean('Accept'))
        self.assertTrue(stream.getboolean('RemoveOnStop'))
        service = config['Service']
        self.assertEqual(service['ExecStart'], '/bin/bash -p ' + str(self.helper))
        self.assertEqual(service['StandardInput'], 'socket')
        self.assertEqual(service['StandardOutput'], 'socket')
        self.assertEqual(service['CapabilityBoundingSet'], 'CAP_NET_ADMIN')
        self.assertEqual(service['RestrictAddressFamilies'], 'AF_UNIX AF_NETLINK')
        self.assertEqual(config['Unit']['PartOf'], self.name + '.socket')

    def test_persistent_install(self):
        (self.root / 'writable').touch()
        self.install(temporary=False, success=False)
        self.assertFalse(self.log.exists())
        (self.root / 'writable').unlink()
        self.install('X' * 64, *self.args[1:], temporary=False)
        self.assertTrue((self.root / 'usr/local/libexec' / self.name).is_file())
        self.assertTrue((self.permanent / (self.name + '.socket')).is_file())
        self.assertIn('enable ' + self.name + '.socket', self.log.read_text())
        self.install(success=False)
        self.assertFalse(self.helper.exists())

    def test_unsafe_arguments(self):
        for index, value in [(0, ''), (0, 'X' * 65), (0, '../id'), (0, 'a\nListenStream=22'),
                             (1, '-a'), (1, 'wlan;touch x'), (1, 'unknown'), (2, '%u'), (2, 'missing')]:
            args = list(self.args)
            args[index] = value
            self.install(*args, success=False)
        self.assertFalse(self.log.exists())
        self.assertFalse(self.helper.exists())

    def test_existing_file_or_symlink_is_not_replaced(self):
        self.units.mkdir(parents=True)
        unit = self.units / (self.name + '@.service')
        unit.symlink_to(self.root / 'missing')
        self.install(success=False)
        self.assertTrue(unit.is_symlink())
        unit.unlink()
        self.helper.write_text('existing')
        self.install(success=False)
        self.assertEqual(self.helper.read_text(), 'existing')
        self.assertFalse(self.log.exists())

    def test_failed_verification_or_start_undoes_own_files(self):
        for step in ['verify', 'start']:
            flag = self.root / ('fail-' + step)
            flag.touch()
            self.install(success=False)
            self.assertFalse(self.helper.exists())
            self.assertFalse(list(self.units.iterdir()))
            flag.unlink()

    @unittest.skipUnless(shutil.which('systemd-analyze'), 'systemd-analyze unavailable')
    def test_rendered_units_verify(self):
        self.install()
        subprocess.run(['systemd-analyze', 'verify', *self.units.iterdir()], check=True, timeout=20)


if __name__ == '__main__':
    unittest.main()
