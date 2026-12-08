#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Zero-dependency two-stage Telnet flasher for ZTE ZXHN Z500 (Stock 4.1.25 -> OpenWrt Universal)."""

from __future__ import annotations

import argparse
from datetime import datetime
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, HTTPServer
import io
import json
from pathlib import Path
import re
import secrets
import socket
import struct
import sys
import tarfile
import threading
import time
import urllib.request


ROOT = Path(__file__).resolve().parent.parent


def _default_stage1_path() -> Path:
    """Prefer sibling z500-mtd-stage1.arm in release bundles, fallback to repo root."""
    sibling = Path(__file__).resolve().parent / 'z500-mtd-stage1.arm'
    return sibling if sibling.is_file() else (ROOT / 'z500-mtd-stage1.arm')
MT76_FIRMWARE_FILES = {
    'mt7603_e2.bin': (
        'https://raw.githubusercontent.com/openwrt/mt76/master/firmware/mt7603_e2.bin',
        'https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek/mt7603_e2.bin',
    ),
    'mediatek/mt7663_n9_v3.bin': (
        'https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek/mt7663_n9_v3.bin',
        'https://raw.githubusercontent.com/openwrt/mt76/master/firmware/mt7663_n9_v3.bin',
    ),
    'mediatek/mt7663pr2h.bin': (
        'https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek/mt7663pr2h.bin',
        'https://raw.githubusercontent.com/openwrt/mt76/master/firmware/mt7663pr2h.bin',
    ),
}

BACKUP_SLICES = (
    ('mtd1_bootloader.bin', '/dev/mtd0', '0x00000000', '0x00100000', 0x00100000),
    ('mtd2_tag.bin', '/dev/mtd0', '0x00100000', '0x00100000', 0x00100000),
    ('mtd3_wifi.bin', '/dev/mtd0', '0x00200000', '0x00100000', 0x00100000),
    ('mtd4_usercfg.bin', '/dev/mtd0', '0x00300000', '0x00200000', 0x00200000),
    ('mtd5_defcfg.bin', '/dev/mtd0', '0x00500000', '0x00200000', 0x00200000),
    ('slot1_ver_blk183.bin', '/dev/mtd0', '0x016e0000', '0x00020000', 0x00020000),
    ('slot2_kernel_orig.bin', '/dev/mtd0', '0x02000000', '0x00380000', 0x00380000),
    ('slot2_ver_blk383.bin', '/dev/mtd0', '0x02fe0000', '0x00020000', 0x00020000),
)


class TelnetClient:
    """Minimal RFC 854 pure-socket Telnet NVT client (no telnetlib required)."""

    IAC = 255
    DONT = 254
    DO = 253
    WONT = 252
    WILL = 251
    SB = 250
    SE = 240

    def __init__(self, host: str, port: int = 23, timeout: float = 15.0) -> None:
        self.host = host
        self.port = port
        self.timeout = timeout
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self._buf = bytearray()

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass

    def local_ip(self) -> str:
        return self.sock.getsockname()[0]

    def _process_raw(self, raw: bytes) -> bytes:
        out = bytearray()
        i = 0
        n = len(raw)
        while i < n:
            b = raw[i]
            if b != self.IAC:
                out.append(b)
                i += 1
                continue
            if i + 1 >= n:
                break
            cmd = raw[i + 1]
            if cmd == self.IAC:
                out.append(self.IAC)
                i += 2
            elif cmd in (self.DO, self.DONT, self.WILL, self.WONT):
                if i + 2 >= n:
                    break
                opt = raw[i + 2]
                if cmd == self.DO:
                    self.sock.sendall(bytes((self.IAC, self.WONT, opt)))
                elif cmd == self.WILL:
                    self.sock.sendall(bytes((self.IAC, self.DONT, opt)))
                i += 3
            elif cmd == self.SB:
                end = raw.find(bytes((self.IAC, self.SE)), i + 2)
                i = (end + 2) if end >= 0 else n
            else:
                i += 2
        return bytes(out)

    def read_until(self, patterns: tuple[bytes, ...], timeout: float | None = None) -> tuple[int, bytes]:
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        while True:
            for idx, pat in enumerate(patterns):
                pos = self._buf.find(pat)
                if pos >= 0:
                    end = pos + len(pat)
                    chunk = bytes(self._buf[:end])
                    del self._buf[:end]
                    return idx, chunk
            rem = deadline - time.monotonic()
            if rem <= 0:
                raise TimeoutError(f'Telnet timeout waiting for {patterns!r}; buffer tail={bytes(self._buf[-200:])!r}')
            self.sock.settimeout(min(rem, 2.0))
            try:
                raw = self.sock.recv(4096)
            except socket.timeout:
                continue
            if not raw:
                raise EOFError('Telnet connection closed by remote host')
            self._buf.extend(self._process_raw(raw))

    def send_line(self, line: str) -> None:
        self.sock.sendall(line.encode('utf-8') + b'\r\n')

    def login(self, username: str | None = None, password: str | None = None) -> None:
        prompts = (b'Login:', b'login:', b'Password:', b'password:', b'/ #', b'~ #', b'# ', b'$ ')
        for _ in range(10):
            try:
                idx, _ = self.read_until(prompts, timeout=6.0)
            except TimeoutError:
                self.send_line('')
                continue
            if idx in (0, 1):
                if not username:
                    raise RuntimeError('Telnet requested username; pass --telnet-user')
                self.send_line(username)
            elif idx in (2, 3):
                if password is None:
                    raise RuntimeError('Telnet requested password; pass --telnet-pass')
                self.send_line(password)
            else:
                break
        init_tok = f'__Z5_INIT_{secrets.token_hex(4)}__'
        self.send_line(f"export PS1=''; printf '\\n%s\\n' '{init_tok}'")
        self.read_until((f'\n{init_tok}\r\n'.encode(), f'\n{init_tok}\n'.encode()), timeout=8.0)

    def run(self, cmd: str, timeout: float = 30.0) -> tuple[int, str]:
        nonce = secrets.token_hex(4)
        b_tag = f'__Z5_B_{nonce}__'
        e_tag = f'__Z5_E_{nonce}__'
        self.send_line(f"printf '\\n%s\\n' '{b_tag}'; ({cmd}); printf '\\n%s:%d:\\n' '{e_tag}' \"$?\"")
        _, chunk = self.read_until((f'\n{e_tag}:'.encode(),), timeout=timeout)
        _, tail = self.read_until((b':\r\n', b':\n'), timeout=5.0)
        rc = int(tail.rstrip(b':\r\n').decode('ascii', errors='replace').strip())
        norm = chunk.replace(b'\r', b'').decode('utf-8', errors='replace')
        b_marker = f'\n{b_tag}\n'
        e_marker = f'\n{e_tag}:'
        b_pos = norm.find(b_marker)
        e_pos = norm.rfind(e_marker)
        start = b_pos + len(b_marker) if b_pos >= 0 else 0
        body = norm[start:e_pos] if e_pos >= start else norm[start:]
        return rc, body.strip()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        while True:
            b = f.read(65536)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


class _EphemeralHTTP:
    """Serve local files cleanly over HTTP/1.0 for BusyBox wget pull fallback."""

    def __init__(self, bind_ip: str, files: dict[str, bytes]) -> None:
        outer = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self) -> None:
                data = outer.files.get(self.path.lstrip('/'))
                if data is None:
                    self.send_response(404)
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header('Content-Length', str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_POST(self) -> None:
                clen = int(self.headers.get('Content-Length', '0'))
                outer.uploads[self.path.lstrip('/')] = self.rfile.read(clen)
                self.send_response(200)
                self.end_headers()

            def log_message(self, fmt: str, *args: object) -> None:
                pass

        self.files = files
        self.uploads: dict[str, bytes] = {}
        self.httpd = HTTPServer((bind_ip, 0), Handler)
        self.port = self.httpd.server_address[1]
        self._thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def __enter__(self) -> _EphemeralHTTP:
        self._thread.start()
        return self

    def __exit__(self, *args: object) -> None:
        self.httpd.shutdown()
        self.httpd.server_close()


def upload_via_telnet_chunks(tc: TelnetClient, remote_path: str, data: bytes) -> None:
    """Upload small/medium file deterministically via BusyBox printf octal escape chunks."""
    tc.run(f'rm -f {remote_path} && : > {remote_path}')
    chunk_size = 160
    for off in range(0, len(data), chunk_size):
        piece = data[off:off + chunk_size]
        escaped = ''.join(f'\\{b:03o}' for b in piece)
        rc, out = tc.run(f"printf '%b' '{escaped}' >> {remote_path}", timeout=15.0)
        if rc != 0:
            raise RuntimeError(f'Chunk upload failed at {off}: rc={rc} out={out}')


def upload_file(tc: TelnetClient, remote_path: str, data: bytes) -> None:
    """Upload file using fast local HTTP pull if busybox wget works, else Telnet chunks."""
    want_sha = hashlib.sha256(data).hexdigest()
    want_md5 = hashlib.md5(data).hexdigest()
    local_ip = tc.local_ip()
    if len(data) > 4096:
        with _EphemeralHTTP(local_ip, {'payload.bin': data}) as srv:
            rc, _ = tc.run(f'wget -q -O {remote_path} http://{local_ip}:{srv.port}/payload.bin', timeout=60.0)
            if rc == 0:
                rc2, out2 = tc.run(
                    f'(sha256sum {remote_path} 2>/dev/null || md5sum {remote_path} 2>/dev/null || '
                    f'([ "{remote_path}" != "/tmp/z500-mtd-stage1" ] && [ -x /tmp/z500-mtd-stage1 ] && '
                    f'/tmp/z500-mtd-stage1 dump {remote_path} 0x0 {hex(len(data))} /dev/null) || '
                    f'wc -c < {remote_path})',
                    timeout=45.0,
                )
                if rc2 == 0 and (want_sha in out2 or want_md5 in out2 or out2.strip() == str(len(data))):
                    return
    upload_via_telnet_chunks(tc, remote_path, data)


def download_remote_file(tc: TelnetClient, remote_path: str, expected_len: int, expected_sha: str) -> bytes:
    """Pull backup slice via fast UDP TFTP PUT, TCP nc, or pure BusyBox hexdump fallback."""
    local_ip = tc.local_ip()

    # Strategy 1: BusyBox tftp -p (present on Z500 Stock Linux 4.1.25; zero-dependency RFC 1350 UDP receiver)
    udp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp_sock.bind((local_ip, 0))
    udp_sock.settimeout(0.15)
    udp_port = udp_sock.getsockname()[1]
    tftp_buf = bytearray()
    tftp_stop = threading.Event()

    def tftp_worker() -> None:
        peer = None
        expected_blk = 1
        while not tftp_stop.is_set():
            try:
                pkt, addr = udp_sock.recvfrom(1024)
            except socket.timeout:
                continue
            except OSError:
                break
            if len(pkt) < 4:
                continue
            opcode = struct.unpack_from('!H', pkt, 0)[0]
            if opcode == 2:  # WRQ
                peer = addr
                if expected_blk == 1 and not tftp_buf:
                    udp_sock.sendto(struct.pack('!HH', 4, 0), peer)
            elif opcode == 3 and (peer is None or addr == peer):  # DATA
                blkno = struct.unpack_from('!H', pkt, 2)[0]
                payload = pkt[4:]
                if blkno == expected_blk:
                    tftp_buf.extend(payload)
                    expected_blk = (expected_blk + 1) & 0xffff
                    udp_sock.sendto(struct.pack('!HH', 4, blkno), addr)
                    if len(payload) < 512:
                        break
                elif blkno == ((expected_blk - 1) & 0xffff):
                    udp_sock.sendto(struct.pack('!HH', 4, blkno), addr)
            elif opcode == 5:  # ERROR
                break

    th_tftp = threading.Thread(target=tftp_worker, daemon=True)
    th_tftp.start()
    rc_tftp, _ = tc.run(f'tftp -p -l {remote_path} -r slice.bin {local_ip} {udp_port}', timeout=90.0)
    tftp_stop.set()
    udp_sock.close()
    th_tftp.join(timeout=2.0)
    if rc_tftp == 0 and len(tftp_buf) == expected_len and hashlib.sha256(tftp_buf).hexdigest() == expected_sha:
        return bytes(tftp_buf)

    # Strategy 2: BusyBox nc TCP stream (where nc is available)
    srv_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv_sock.bind((local_ip, 0))
    srv_sock.listen(1)
    srv_sock.settimeout(8.0)
    port = srv_sock.getsockname()[1]
    received = bytearray()

    def accept_worker() -> None:
        try:
            conn, _ = srv_sock.accept()
            conn.settimeout(30.0)
            while True:
                blk = conn.recv(65536)
                if not blk:
                    break
                received.extend(blk)
            conn.close()
        except OSError:
            pass

    th = threading.Thread(target=accept_worker, daemon=True)
    th.start()
    rc, _ = tc.run(f'nc {local_ip} {port} < {remote_path}', timeout=60.0)
    th.join(timeout=5.0)
    srv_sock.close()
    if rc == 0 and len(received) == expected_len and hashlib.sha256(received).hexdigest() == expected_sha:
        return bytes(received)

    # Strategy 3: Pure BusyBox hexdump -s OFFSET -n CNT over Telnet using 8 KiB blocks (no dd required)
    chunks: list[bytes] = []
    step = 8192
    total_blocks = (expected_len + step - 1) // step
    for idx in range(total_blocks):
        cnt = min(step, expected_len - idx * step)
        hd_cmd = f'hexdump -s {idx * step} -n {cnt} -v -e \'1/1 "%02x"\' {remote_path}'
        rc_h, hex_out = tc.run(hd_cmd, timeout=60.0)
        if rc_h != 0:
            raise RuntimeError(f'Fallback hexdump failed at block {idx}: rc={rc_h}')
        cleaned = re.sub(r'[^0-9a-fA-F]', '', hex_out)
        chunks.append(bytes.fromhex(cleaned))
    blob = b''.join(chunks)
    if len(blob) != expected_len or hashlib.sha256(blob).hexdigest() != expected_sha:
        raise RuntimeError(f'Downloaded {remote_path} failed length/SHA-256 check')
    return blob


def ensure_stage1(tc: TelnetClient, stage1_path: Path) -> None:
    s1_bytes = stage1_path.read_bytes()
    upload_file(tc, '/tmp/z500-mtd-stage1', s1_bytes)
    rc, _ = tc.run('chmod 0755 /tmp/z500-mtd-stage1')
    if rc != 0:
        raise RuntimeError('Failed to chmod +x /tmp/z500-mtd-stage1')


def stop_oem_slot_sync(tc: TelnetClient) -> None:
    """Prevent OEM syn_version daemon from overwriting Slot 2 during stock Linux 4.1.25 execution."""
    tc.run('killall -9 syn_version 2>/dev/null || true; rm -f /var/syn_version 2>/dev/null || true; sleep 1')


def parse_json_output(raw: str) -> dict:
    for line in reversed(raw.splitlines()):
        s = line.strip()
        if s.startswith('{') and s.endswith('}'):
            return json.loads(s)
    raise ValueError(f'No JSON object in output: {raw!r}')


def run_check(tc: TelnetClient, stage1_path: Path) -> dict:
    rc, uid = tc.run('id -u')
    if rc != 0 or uid.strip().splitlines()[-1].strip() != '0':
        raise RuntimeError(f'Expected root shell (id -u == 0), got: {uid!r}')
    stop_oem_slot_sync(tc)
    ensure_stage1(tc, stage1_path)
    rc, out = tc.run('/tmp/z500-mtd-stage1 info', timeout=60.0)
    if rc != 0:
        raise RuntimeError(f'stage1 info failed (rc={rc}): {out}')
    return parse_json_output(out)


def run_backup(tc: TelnetClient, stage1_path: Path, backup_dir: Path) -> dict:
    backup_dir.mkdir(parents=True, exist_ok=True)
    info = run_check(tc, stage1_path)
    manifest: dict[str, object] = {'created_at': datetime.now().isoformat(), 'info': info, 'slices': {}}
    slices: dict[str, dict[str, object]] = {}
    for fname, dev, ofs_hex, len_hex, expected_len in BACKUP_SLICES:
        remote_tmp = '/tmp/.z5backup.bin'
        rc, out = tc.run(f'/tmp/z500-mtd-stage1 dump {dev} {ofs_hex} {len_hex} {remote_tmp}', timeout=60.0)
        if rc != 0:
            raise RuntimeError(f'Dump failed for {fname}: {out}')
        meta = parse_json_output(out)
        if meta.get('bytes') != expected_len:
            raise RuntimeError(f'Unexpected dump byte count for {fname}: {meta}')
        blob = download_remote_file(tc, remote_tmp, expected_len, str(meta['sha256']))
        tc.run(f'rm -f {remote_tmp}')
        local_file = backup_dir / fname
        local_file.write_bytes(blob)
        slices[fname] = {'bytes': len(blob), 'sha256': meta['sha256'], 'offset': ofs_hex}
        print(f'[backup] {fname}: {len(blob)} B sha256={meta["sha256"][:16]}...', flush=True)
    manifest['slices'] = slices
    (backup_dir / 'backup-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    return manifest


def verify_existing_backup(backup_dir: Path) -> dict:
    mf_path = backup_dir / 'backup-manifest.json'
    if not mf_path.is_file():
        raise FileNotFoundError(f'Missing {mf_path}')
    manifest = json.loads(mf_path.read_text(encoding='utf-8'))
    for fname, _dev, _ofs, _len, expected_len in BACKUP_SLICES:
        p = backup_dir / fname
        entry = manifest['slices'].get(fname)
        if not p.is_file() or p.stat().st_size != expected_len or not entry:
            raise ValueError(f'Invalid backup slice {fname} in {backup_dir}')
        if sha256_file(p) != entry['sha256']:
            raise ValueError(f'SHA-256 mismatch for {p}')
    return manifest


def load_mt76_firmware_tar(args: argparse.Namespace) -> bytes | None:
    fw_blobs: dict[str, bytes] = {}
    if args.mt76_fw_dir:
        d = Path(args.mt76_fw_dir)
        for rel in MT76_FIRMWARE_FILES:
            cand = d / rel
            if not cand.is_file():
                cand = d / Path(rel).name
            if not cand.is_file():
                raise FileNotFoundError(f'Missing {d / rel} or {d / Path(rel).name}')
            fw_blobs[rel] = cand.read_bytes()
    elif args.download_mt76_fw:
        for rel, urls in MT76_FIRMWARE_FILES.items():
            last_err: Exception | None = None
            for url in urls:
                try:
                    req = urllib.request.Request(url, headers={'User-Agent': 'z500-telnet-flash/1.0'})
                    with urllib.request.urlopen(req, timeout=30) as resp:
                        fw_blobs[rel] = resp.read()
                    break
                except Exception as exc:
                    last_err = exc
            if rel not in fw_blobs:
                raise RuntimeError(f'Failed to download {rel} from {urls}: {last_err}')
    else:
        return None

    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w:gz') as tf:
        for name, data in fw_blobs.items():
            ti = tarfile.TarInfo(name=name)
            ti.size = len(data)
            ti.mode = 0o644
            tf.addfile(ti, io.BytesIO(data))
    return buf.getvalue()


def http_json(host: str, port: int, method: str, path: str, body: bytes | None = None,
              headers: dict[str, str] | None = None, timeout: float = 30.0) -> tuple[int, dict]:
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        hdrs = dict(headers or {})
        if body is not None:
            hdrs['Content-Length'] = str(len(body))
        conn.request(method, path, body=body, headers=hdrs)
        resp = conn.getresponse()
        raw = resp.read().decode('utf-8', errors='replace')
        return resp.status, json.loads(raw) if raw.strip().startswith('{') else {'raw': raw}
    finally:
        conn.close()


def wait_stage2(host: str, port: int, timeout_s: float = 120.0) -> tuple[str, dict]:
    candidates = [host, '192.168.5.1'] if host == '192.168.1.1' else [host]
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        for cand in candidates:
            try:
                code, data = http_json(cand, port, 'GET', '/status', timeout=2.0)
                if code == 200 and data.get('ready') is True:
                    return cand, data
            except (OSError, ValueError, http.client.HTTPException):
                pass
        time.sleep(2.0)
    raise TimeoutError(f'Timed out waiting for Stage 2 provisioner at http://{host}:{port}/status')


def wait_luci(host: str, port: int = 80, timeout_s: float = 120.0) -> int:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        conn = http.client.HTTPConnection(host, port, timeout=3.0)
        try:
            conn.request('GET', '/')
            resp = conn.getresponse()
            resp.read()
            if resp.status in (200, 301, 302, 307, 308):
                return resp.status
        except (OSError, http.client.HTTPException):
            pass
        finally:
            conn.close()
        time.sleep(2.0)
    raise TimeoutError(f'Timed out waiting for LuCI HTTP at http://{host}:{port}/')


def cmd_flash(args: argparse.Namespace) -> int:
    stage1_path = Path(args.stage1)
    kernel_path = Path(args.kernel)
    bundle_path = Path(args.bundle)
    kernel_bytes = kernel_path.read_bytes()
    kernel_sha = hashlib.sha256(kernel_bytes).hexdigest()
    bundle_bytes = bundle_path.read_bytes()
    bundle_sha = hashlib.sha256(bundle_bytes).hexdigest()
    mt76_tar = load_mt76_firmware_tar(args)

    tc = TelnetClient(args.telnet_host, args.telnet_port, timeout=20.0)
    try:
        tc.login(args.telnet_user, args.telnet_pass)
        if args.use_existing_backup:
            bdir = Path(args.use_existing_backup)
            verify_existing_backup(bdir)
            info = run_check(tc, stage1_path)
            print(f'[backup] Verified existing backup at {bdir}', flush=True)
        else:
            bdir = Path(args.backup_dir or f'z500-backup-{datetime.now().strftime("%Y%m%d-%H%M%S")}')
            manifest = run_backup(tc, stage1_path, bdir)
            info = manifest['info']

        if info['crit_bad'] or info['slot1_bad'] or info['slot2_bad']:
            raise RuntimeError(f'Unsafe NAND bad blocks detected: {info}')
        if not info['slot1']['valid']:
            raise RuntimeError(f'Stock Slot 1 fallback is invalid; aborting safely: {info}')
        if not info['data_blank'] and not args.allow_existing_data:
            raise RuntimeError('Blocks 520..999 are not blank; pass --allow-existing-data to overwrite')

        print('[stage1] Uploading kernel.uImage...', flush=True)
        upload_file(tc, '/tmp/z500-kernel.uImage', kernel_bytes)
        print('[stage1] Flashing Slot 2 (256..283 + 383 last)...', flush=True)
        rc, out = tc.run(f'/tmp/z500-mtd-stage1 flash-slot2 /tmp/z500-kernel.uImage {kernel_sha}', timeout=180.0)
        if rc != 0:
            raise RuntimeError(f'flash-slot2 failed (rc={rc}): {out}')
        receipt = parse_json_output(out)
        if not receipt.get('ok'):
            raise RuntimeError(f'Unexpected flash-slot2 receipt: {receipt}')
        print(f'[stage1] OK seq={receipt["new_seq"]} pages={receipt["written_pages"]}', flush=True)
        if not info['data_blank'] and args.allow_existing_data:
            print('[stage1] Wiping stale z500-data UBI probe header (blocks 520..535)...', flush=True)
            rc_w, out_w = tc.run('/tmp/z500-mtd-stage1 wipe-data-hdr', timeout=90.0)
            if rc_w != 0:
                raise RuntimeError(f'wipe-data-hdr failed (rc={rc_w}): {out_w}')
            w_rec = parse_json_output(out_w)
            if not w_rec.get('ok'):
                raise RuntimeError(f'Unexpected wipe-data-hdr receipt: {w_rec}')
        if not args.no_reboot:
            tc.send_line('sync && reboot')
            time.sleep(0.5)
            time.sleep(1.0)
    finally:
        tc.close()

    print(f'[stage2] Waiting for OpenWrt Stage-2 provisioner on http://{args.stage2_host}:{args.stage2_port}...', flush=True)
    active_host, st = wait_stage2(args.stage2_host, args.stage2_port, timeout_s=args.wait_timeout)
    print(f'[stage2] Ready on {active_host}: {st}', flush=True)

    if mt76_tar is not None:
        fw_sha = hashlib.sha256(mt76_tar).hexdigest()
        code, res = http_json(active_host, args.stage2_port, 'POST', '/mt76-fw',
                              body=mt76_tar, headers={'X-Sha256': fw_sha}, timeout=60.0)
        if code != 200 or not res.get('ok'):
            raise RuntimeError(f'MT76 firmware upload failed: {code} {res}')
        print('[stage2] MT76 firmware staged.', flush=True)

    prov_hdrs = {'X-Sha256': bundle_sha}
    if args.allow_existing_data:
        prov_hdrs['X-Force-Erase'] = '1'
    code, res = http_json(active_host, args.stage2_port, 'POST', '/provision',
                          body=bundle_bytes, headers=prov_hdrs, timeout=180.0)
    if code != 200 or not res.get('ok'):
        raise RuntimeError(f'Rootfs provision failed: {code} {res}')
    print(f'[stage2] Provisioned & rebooting: {res}', flush=True)

    if not args.skip_luci_check:
        status = wait_luci(args.stage2_host, port=args.luci_port, timeout_s=args.wait_timeout)
        print(f'[done] OpenWrt LuCI HTTP {status} ready at http://{args.stage2_host}/', flush=True)
    return 0


def cmd_restore_stock(args: argparse.Namespace) -> int:
    tc = TelnetClient(args.telnet_host, args.telnet_port, timeout=20.0)
    try:
        tc.login(args.telnet_user, args.telnet_pass)
        stop_oem_slot_sync(tc)
        ensure_stage1(tc, Path(args.stage1))
        rc, out = tc.run('/tmp/z500-mtd-stage1 restore-stock', timeout=60.0)
        if rc != 0:
            raise RuntimeError(f'restore-stock failed (rc={rc}): {out}')
        receipt = parse_json_output(out)
        print(json.dumps(receipt, indent=2))
        if not args.no_reboot:
            tc.send_line('sync && reboot')
            time.sleep(0.5)
    finally:
        tc.close()
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--telnet-host', default='192.168.5.1')
    p.add_argument('--telnet-port', type=int, default=23)
    p.add_argument('--telnet-user', default='root')
    p.add_argument('--telnet-pass', default=None)
    p.add_argument('--stage1', default=str(_default_stage1_path()))

    sub = p.add_subparsers(dest='cmd', required=True)
    sub.add_parser('check', help='Verify stock NAND geometry, bad blocks, and Slot 1 fallback')

    pb = sub.add_parser('backup', help='Back up mtd1..mtd5 and dual-slot version headers')
    pb.add_argument('--backup-dir', required=True)

    pf = sub.add_parser('flash', help='Full two-stage flash: Stock Telnet -> OpenWrt 25.12.6')
    pf.add_argument('--kernel', required=True, help='Path to kernel.uImage (Z500 OPENWRT UNIVERSAL)')
    pf.add_argument('--bundle', required=True, help='Path to z500-rootfs-bundle.tar.gz')
    pf.add_argument('--backup-dir', default=None)
    pf.add_argument('--use-existing-backup', default=None)
    pf.add_argument('--mt76-fw-dir', default=None, help='Directory containing mt7603_e2.bin, mt7663_n9_v3.bin, mt7663pr2h.bin')
    pf.add_argument('--download-mt76-fw', action='store_true', help='Fetch MT76 firmware from upstream linux-firmware')
    pf.add_argument('--allow-existing-data', action='store_true', help='Erase non-FF data in blocks 520..999')
    pf.add_argument('--stage2-host', default='192.168.1.1')
    pf.add_argument('--stage2-port', type=int, default=8855)
    pf.add_argument('--luci-port', type=int, default=80)
    pf.add_argument('--wait-timeout', type=float, default=120.0)
    pf.add_argument('--no-reboot', action='store_true')
    pf.add_argument('--skip-luci-check', action='store_true')

    pr = sub.add_parser('restore-stock', help='Erase Slot 2 version block (383) to restore Stock Slot 1')
    pr.add_argument('--no-reboot', action='store_true')
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.cmd == 'check':
        tc = TelnetClient(args.telnet_host, args.telnet_port)
        try:
            tc.login(args.telnet_user, args.telnet_pass)
            print(json.dumps(run_check(tc, Path(args.stage1)), indent=2))
        finally:
            tc.close()
        return 0
    if args.cmd == 'backup':
        tc = TelnetClient(args.telnet_host, args.telnet_port)
        try:
            tc.login(args.telnet_user, args.telnet_pass)
            run_backup(tc, Path(args.stage1), Path(args.backup_dir))
        finally:
            tc.close()
        return 0
    if args.cmd == 'flash':
        return cmd_flash(args)
    if args.cmd == 'restore-stock':
        return cmd_restore_stock(args)
    return 2


if __name__ == '__main__':
    sys.exit(main())
