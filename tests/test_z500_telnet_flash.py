# SPDX-License-Identifier: MIT
"""Self-contained unit tests for z500_telnet_flash CLI & transfer fallbacks."""

from __future__ import annotations

import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import io
import json
from pathlib import Path
import re
import shlex
import socket
import struct
import sys
import tarfile
import tempfile
import threading
import unittest
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import z500_telnet_flash as ztf


def _make_dummy_uimage() -> bytes:
    """Create a minimal valid legacy uImage header + synthetic payload."""
    payload = b'Z500_UNIVERSAL_TEST_KERNEL_' * 256
    hdr = bytearray(64)
    struct.pack_into(
        '>IIIIIII', hdr, 0,
        0x27051956, 0, 0, len(payload), 0x42000000, 0x00050042,
        0,
    )
    import zlib
    struct.pack_into('>I', hdr, 24, zlib.crc32(payload) & 0xFFFFFFFF)
    hdr[28:32] = bytes((5, 2, 1, 0))
    hdr[32:64] = b'Z500 OPENWRT UNIVERSAL'.ljust(32, b'\x00')
    struct.pack_into('>I', hdr, 4, zlib.crc32(hdr) & 0xFFFFFFFF)
    return bytes(hdr) + payload


def _make_dummy_bundle() -> bytes:
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w:gz') as tf:
        data = b'root::0:0:99999:7:::\n'
        ti = tarfile.TarInfo('etc/shadow')
        ti.size = len(data)
        tf.addfile(ti, io.BytesIO(data))
    return buf.getvalue()


def _synthetic_slices() -> dict[str, bytes]:
    return {
        fname: ((fname.encode() * ((size // len(fname)) + 1))[:size])
        for fname, _dev, _ofs, _len, size in ztf.BACKUP_SLICES
    }


def _tftp_put_file(host: str, port: int, data: bytes) -> None:
    """Send data using minimal RFC 1350 TFTP WRQ over UDP."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(5.0)
    try:
        wrq = b'\x00\x02backup.bin\x00octet\x00'
        sock.sendto(wrq, (host, port))
        ack, srv_addr = sock.recvfrom(512)
        assert ack[:4] == b'\x00\x04\x00\x00', ack
        blk = 1
        pos = 0
        while True:
            chunk = data[pos:pos + 512]
            pkt = b'\x00\x03' + struct.pack('>H', blk) + chunk
            sock.sendto(pkt, srv_addr)
            ack, _ = sock.recvfrom(512)
            assert ack[:4] == b'\x00\x04' + struct.pack('>H', blk), ack
            pos += len(chunk)
            blk = (blk + 1) & 0xFFFF
            if len(chunk) < 512:
                break
    finally:
        sock.close()


class _MockTelnetServer:
    """Minimal RFC 854 Telnet + Stock shell + Stage-1 behavior simulator."""

    def __init__(self, slices: dict[str, bytes], on_reboot=None,
                 data_blank: bool = True, download_mode: str = 'tftp'):
        self.slices = slices
        self.on_reboot = on_reboot
        self.data_blank = data_blank
        self.download_mode = download_mode
        self.commands: list[str] = []
        self.files: dict[str, bytes] = {}
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.bind(('127.0.0.1', 0))
        self._sock.listen(8)
        self.port = self._sock.getsockname()[1]
        self._stop = False
        self._thread = threading.Thread(target=self._serve, daemon=True)

    def __enter__(self):
        self._thread.start()
        return self

    def __exit__(self, *_args):
        self._stop = True
        try:
            self._sock.close()
        except OSError:
            pass
        self._thread.join(timeout=2.0)

    def _serve(self):
        while not self._stop:
            try:
                conn, _ = self._sock.accept()
            except OSError:
                break
            threading.Thread(target=self._handle_client, args=(conn,), daemon=True).start()

    def _run_shell_cmd(self, cmd: str) -> tuple[int, str]:
        self.commands.append(cmd)
        if cmd == 'id -u':
            return 0, '0\n'
        if cmd.startswith('killall -9 syn_version'):
            return 0, ''
        if cmd.startswith('printf ') and '>> ' in cmd and 'base64 -d' in cmd:
            return 1, 'base64: not found\n'
        m_uue = re.match(r"printf '%s\\n' ('.*') \| uudecode > /dev/null 2>&1 \|\| \{.*\}$", cmd)
        if m_uue:
            return 1, 'uudecode: not found\n'
        m_b64 = re.match(r"printf '%s' '([^']+)' \| base64 -d > (\S+)$", cmd)
        if m_b64:
            import base64
            self.files[m_b64.group(2)] = base64.b64decode(m_b64.group(1))
            return 0, ''
        if cmd.startswith('rm -f ') and ' && : > ' in cmd:
            m_rst = re.match(r'^rm -f (\S+) && : > (\S+)$', cmd)
            if m_rst:
                self.files[m_rst.group(2)] = b''
                return 0, ''
        m_wget = re.match(r'^wget -q -O (\S+) (http://\S+)$', cmd)
        if m_wget:
            dst, url = m_wget.group(1), m_wget.group(2)
            with urllib.request.urlopen(url, timeout=5.0) as resp:
                self.files[dst] = resp.read()
            return 0, ''
        m_ck = re.match(r'^\(sha256sum (\S+) ', cmd)
        if m_ck:
            p = m_ck.group(1)
            return 0, f'{hashlib.sha256(self.files[p]).hexdigest()}  {p}\n'
        m_chunk = re.match(r"^printf '%b' '([^']*)' >> (\S+)$", cmd)
        if m_chunk:
            data = bytes(int(o, 8) for o in re.findall(r'\\([0-7]{3})', m_chunk.group(1)))
            self.files[m_chunk.group(2)] = self.files.get(m_chunk.group(2), b'') + data
            return 0, ''
        m_trunc = re.match(r'^: > (\S+)$', cmd)
        if m_trunc:
            self.files[m_trunc.group(1)] = b''
            return 0, ''
        if cmd.startswith('chmod 0755 '):
            return 0, ''
        if cmd.startswith('rm -f '):
            for tok in shlex.split(cmd)[2:]:
                self.files.pop(tok, None)
            return 0, ''
        if cmd == '/tmp/z500-mtd-stage1 info':
            return 0, json.dumps({
                'geometry': {'size': 134217728, 'erasesize': 131072, 'writesize': 2048, 'oobsize': 64},
                'total_bad': 0, 'crit_bad': 0, 'slot1_bad': 0, 'slot2_bad': 0, 'data_bad': 0,
                'slot1': {'valid': True, 'seq': 20},
                'slot2': {'valid': True, 'blank': False, 'seq': 25},
                'data_blank': self.data_blank,
            }) + '\n'
        if cmd.startswith('/tmp/z500-mtd-stage1 dump '):
            parts = shlex.split(cmd)
            ofs = int(parts[3], 0)
            by_ofs = {int(o, 0): fname for fname, _d, o, _l, _sz in ztf.BACKUP_SLICES}
            blob = self.slices[by_ofs[ofs]]
            self.files[parts[5]] = blob
            return 0, json.dumps({'ok': True, 'bytes': len(blob), 'sha256': hashlib.sha256(blob).hexdigest()}) + '\n'
        if cmd.startswith('/tmp/z500-mtd-stage1 flash-slot2 '):
            parts = shlex.split(cmd)
            img = self.files[parts[2]]
            if hashlib.sha256(img).hexdigest() != parts[3]:
                return 1, '{"error":"sha mismatch"}\n'
            return 0, json.dumps({'ok': True, 'action': 'flash-slot2', 'new_seq': 26, 'written_pages': 1409}) + '\n'
        if cmd == '/tmp/z500-mtd-stage1 wipe-data-hdr':
            self.data_blank = True
            return 0, json.dumps({'ok': True, 'action': 'wipe-data-hdr', 'first_block': 520, 'last_block': 535, 'erased': 16}) + '\n'
        if cmd == '/tmp/z500-mtd-stage1 restore-stock':
            return 0, json.dumps({'ok': True, 'action': 'restore-stock', 'erased_block': 383}) + '\n'

        m_tftp = re.search(r'tftp -p -l (\S+) (\S+) (\d+); echo TFTP:\$\?', cmd)
        if m_tftp:
            src, host, port = m_tftp.group(1), m_tftp.group(2), int(m_tftp.group(3))
            if self.download_mode != 'tftp':
                return 0, 'TFTP:1\n'
            _tftp_put_file(host, port, self.files[src])
            return 0, 'TFTP:0\n'

        m_nc = re.search(r'nc (\S+) (\d+) < (\S+); echo NC:\$\?', cmd)
        if m_nc:
            host, port, src = m_nc.group(1), int(m_nc.group(2)), m_nc.group(3)
            if self.download_mode != 'nc':
                return 0, 'NC:1\n'
            with socket.create_connection((host, port), timeout=5.0) as s:
                s.sendall(self.files[src])
            return 0, 'NC:0\n'

        m_hex = re.search(r'hexdump -s (\d+) -n (\d+) -v -e .+ (\S+)$', cmd)
        if m_hex:
            ofs, nbytes, src = int(m_hex.group(1)), int(m_hex.group(2)), m_hex.group(3)
            return 0, self.files[src][ofs:ofs + nbytes].hex() + '\n'

        return 127, f'unsupported cmd: {cmd}\n'

    def _handle_client(self, conn: socket.socket):
        buf = b''
        try:
            conn.sendall(b'login: ')
            while b'\n' not in buf:
                d = conn.recv(4096)
                if not d:
                    return
                buf += d
            buf = buf.split(b'\n', 1)[1]
            conn.sendall(b'Password: ')
            while b'\n' not in buf:
                d = conn.recv(4096)
                if not d:
                    return
                buf += d
            buf = buf.split(b'\n', 1)[1]
            conn.sendall(b'# ')
            while not self._stop:
                while b'\n' not in buf:
                    d = conn.recv(4096)
                    if not d:
                        return
                    buf += d
                line_b, buf = buf.split(b'\n', 1)
                line = line_b.decode('utf-8', errors='replace').strip()
                if line == 'sync && reboot':
                    self.commands.append(line)
                    if self.on_reboot is not None:
                        threading.Timer(0.15, self.on_reboot).start()
                    return
                m_init = re.match(r"^export PS1=''; printf '\\n%s\\n' '([^']+)'$", line)
                if m_init:
                    conn.sendall(f'\n{m_init.group(1)}\n'.encode('utf-8'))
                    continue
                m_run = re.match(
                    r"^printf '\\n%s\\n' '([^']+)'; \((.+)\); printf '\\n%s:%d:\\n' '([^']+)' \"\$\?\"$",
                    line,
                )
                if m_run:
                    b_tag, inner_cmd, e_tag = m_run.group(1), m_run.group(2), m_run.group(3)
                    rc, out = self._run_shell_cmd(inner_cmd)
                    conn.sendall(f'\n{b_tag}\n{out}\n{e_tag}:{rc}:\n'.encode('utf-8'))
                else:
                    conn.sendall(b'# ')
        except OSError:
            pass
        finally:
            conn.close()


class _MockStage2AndLuci:
    """In-memory Stage-2 provision HTTP (:8855) + post-reboot LuCI HTTP (:80)."""

    def __init__(self, expected_bundle_sha: str):
        self.expected_bundle_sha = expected_bundle_sha
        self.stage2_ready = threading.Event()
        self.provisioned = threading.Event()
        self.mt76_fw_tar: bytes | None = None
        self.provision_tar: bytes | None = None
        self.provision_headers: dict[str, str] = {}
        parent = self

        class S2Handler(BaseHTTPRequestHandler):
            def log_message(self, *_args):
                return

            def do_GET(self):
                if not parent.stage2_ready.is_set() or parent.provisioned.is_set():
                    self.send_response(503)
                    self.end_headers()
                    return
                if self.path == '/status':
                    body = json.dumps({
                        'ready': True, 'wifi_2g_chip': '0x7603', 'wifi_2g_mac_valid': True,
                        'wifi_5g_chip': '0x7663', 'wifi_5g_mac_valid': True,
                    }).encode('utf-8')
                    self.send_response(200)
                    self.send_header('Content-Type', 'application/json')
                    self.send_header('Content-Length', str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                self.send_response(404)
                self.end_headers()

            def do_POST(self):
                n = int(self.headers.get('Content-Length', '0'))
                data = self.rfile.read(n)
                if self.path == '/mt76-fw':
                    parent.mt76_fw_tar = data
                    body = json.dumps({'ok': True, 'sha256': hashlib.sha256(data).hexdigest()}).encode('utf-8')
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(body)
                    return
                if self.path == '/provision':
                    parent.provision_tar = data
                    parent.provision_headers = {k: v for k, v in self.headers.items()}
                    ok = hashlib.sha256(data).hexdigest() == parent.expected_bundle_sha
                    body = json.dumps({'ok': ok}).encode('utf-8')
                    self.send_response(200 if ok else 400)
                    self.end_headers()
                    self.wfile.write(body)
                    if ok:
                        threading.Timer(0.1, parent.provisioned.set).start()
                    return
                self.send_response(404)
                self.end_headers()

        class LuciHandler(BaseHTTPRequestHandler):
            def log_message(self, *_args):
                return

            def do_GET(self):
                if not parent.provisioned.is_set():
                    self.send_response(503)
                    self.end_headers()
                    return
                body = b'<html><title>Z500 - LuCI</title></html>'
                self.send_response(200)
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        self.s2 = HTTPServer(('127.0.0.1', 0), S2Handler)
        self.luci = HTTPServer(('127.0.0.1', 0), LuciHandler)
        self.s2_port = self.s2.server_address[1]
        self.luci_port = self.luci.server_address[1]

    def __enter__(self):
        threading.Thread(target=self.s2.serve_forever, daemon=True).start()
        threading.Thread(target=self.luci.serve_forever, daemon=True).start()
        return self

    def __exit__(self, *_args):
        self.s2.shutdown()
        self.s2.server_close()
        self.luci.shutdown()
        self.luci.server_close()


class Z500TelnetFlashTests(unittest.TestCase):
    def setUp(self):
        self.slices = _synthetic_slices()

    def test_check_and_backup_cli(self):
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            stage1 = tdp / 'z500-mtd-stage1.arm'
            stage1.write_bytes(b'DUMMY_ARM_STAGE1_' * 16)
            bdir = tdp / 'backup'
            with _MockTelnetServer(self.slices) as srv:
                rc1 = ztf.main([
                    '--telnet-host', '127.0.0.1', '--telnet-port', str(srv.port),
                    '--telnet-pass', 'pass', '--stage1', str(stage1), 'check',
                ])
                self.assertEqual(rc1, 0)
                rc2 = ztf.main([
                    '--telnet-host', '127.0.0.1', '--telnet-port', str(srv.port),
                    '--telnet-pass', 'pass', '--stage1', str(stage1),
                    'backup', '--backup-dir', str(bdir),
                ])
                self.assertEqual(rc2, 0)
            mf = ztf.verify_existing_backup(bdir)
            self.assertEqual(set(mf['slices'].keys()), {s[0] for s in ztf.BACKUP_SLICES})

    def test_flash_cli_and_allow_existing_data(self):
        uimage = _make_dummy_uimage()
        bundle = _make_dummy_bundle()
        bundle_sha = hashlib.sha256(bundle).hexdigest()
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            stage1 = tdp / 'z500-mtd-stage1.arm'
            stage1.write_bytes(b'DUMMY_ARM_STAGE1_' * 16)
            kernel = tdp / 'kernel.uImage'
            kernel.write_bytes(uimage)
            btar = tdp / 'z500-rootfs-bundle.tar.gz'
            btar.write_bytes(bundle)
            fw_dir = tdp / 'fw'
            fw_dir.mkdir()
            for rel in ztf.MT76_FIRMWARE_FILES:
                (fw_dir / Path(rel).name).write_bytes(b'MT76_' + rel.encode() * 32)
            bdir = tdp / 'bak'

            with _MockStage2AndLuci(bundle_sha) as http_sim, \
                 _MockTelnetServer(self.slices, on_reboot=http_sim.stage2_ready.set) as srv:
                rc = ztf.main([
                    '--telnet-host', '127.0.0.1', '--telnet-port', str(srv.port),
                    '--telnet-pass', 'pass', '--stage1', str(stage1),
                    'flash', '--kernel', str(kernel), '--bundle', str(btar),
                    '--backup-dir', str(bdir), '--mt76-fw-dir', str(fw_dir),
                    '--stage2-host', '127.0.0.1', '--stage2-port', str(http_sim.s2_port),
                    '--luci-port', str(http_sim.luci_port), '--wait-timeout', '15',
                ])
                self.assertEqual(rc, 0)
                self.assertIsNotNone(http_sim.mt76_fw_tar)
                self.assertEqual(http_sim.provision_tar, bundle)

            with _MockStage2AndLuci(bundle_sha) as http_sim2, \
                 _MockTelnetServer(self.slices, on_reboot=http_sim2.stage2_ready.set, data_blank=False) as srv2:
                rc2 = ztf.main([
                    '--telnet-host', '127.0.0.1', '--telnet-port', str(srv2.port),
                    '--telnet-pass', 'pass', '--stage1', str(stage1),
                    'flash', '--kernel', str(kernel), '--bundle', str(btar),
                    '--use-existing-backup', str(bdir), '--allow-existing-data',
                    '--stage2-host', '127.0.0.1', '--stage2-port', str(http_sim2.s2_port),
                    '--luci-port', str(http_sim2.luci_port), '--wait-timeout', '15',
                ])
                self.assertEqual(rc2, 0)
                self.assertEqual(http_sim2.provision_headers.get('X-Force-Erase'), '1')
                self.assertTrue(any('wipe-data-hdr' in c for c in srv2.commands))

    def test_restore_stock_cli(self):
        with tempfile.TemporaryDirectory() as td:
            stage1 = Path(td) / 'z500-mtd-stage1.arm'
            stage1.write_bytes(b'DUMMY_ARM_STAGE1_' * 16)
            with _MockTelnetServer(self.slices) as srv:
                rc = ztf.main([
                    '--telnet-host', '127.0.0.1', '--telnet-port', str(srv.port),
                    '--telnet-pass', 'pass', '--stage1', str(stage1), 'restore-stock',
                ])
                self.assertEqual(rc, 0)
                self.assertTrue(any('restore-stock' in c for c in srv.commands))
                self.assertTrue(any('sync && reboot' in c for c in srv.commands))

    def test_download_tftp_nc_and_hexdump_fallbacks(self):
        sample = bytes((i * 37) & 0xFF for i in range(10000))
        sha = hashlib.sha256(sample).hexdigest()
        for mode, expect_cmd in (('tftp', 'tftp -p -l '), ('nc', 'nc 127.0.0.1 '), ('hexdump', 'hexdump -s 8192 -n 1808')):
            with self.subTest(mode=mode), _MockTelnetServer(self.slices, download_mode=mode) as srv:
                srv.files['/tmp/sample.bin'] = sample
                tc = ztf.TelnetClient('127.0.0.1', srv.port, timeout=10.0)
                try:
                    tc.login('root', 'pass')
                    got = ztf.download_remote_file(tc, '/tmp/sample.bin', len(sample), sha)
                    self.assertEqual(got, sample)
                    self.assertTrue(any(expect_cmd in c for c in srv.commands))
                finally:
                    tc.close()


if __name__ == '__main__':
    unittest.main()
