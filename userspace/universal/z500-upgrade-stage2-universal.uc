#!/usr/bin/ucode
// SPDX-License-Identifier: MIT
'use strict';

import * as fs from 'fs';

const slot2_image_path = '/sys/bus/spi/devices/spi0.0/slot2_image';
const slot2_commit_path = '/sys/bus/spi/devices/spi0.0/slot2_commit';
const slot2_state_path = '/sys/bus/spi/devices/spi0.0/slot2_state';
const data_state_path = '/sys/bus/spi/devices/spi0.0/data_state';
const boot_id_path = '/proc/sys/kernel/random/boot_id';
const kexec_loaded_path = '/sys/kernel/kexec_loaded';
const stage2_binding_path = '/etc/z500-sysupgrade-stage2.json';
const staged_uimage_path = '/firmware.uImage';
const sha256_bin = '/usr/libexec/z500-upgrade-check/sha256sum';
const reboot_bin = '/usr/libexec/z500/reboot-now';
const kexec_bin = '/usr/sbin/kexec';

function reject(message) {
	warn(message + '\n');
	exit(1);
}

function shquote(value) {
	return "'" + replace(value, "'", "'\\''") + "'";
}

function find_data_flags_path() {
	for (let i = 0; i < 16; i++) {
		let base = '/sys/class/mtd/mtd' + i + '/';
		if (trim(fs.readfile(base + 'name') ?? '') == 'z500-data')
			return base + 'flags';
	}
	return null;
}

function stream_to_sysfs(src, dst) {
	let st = fs.lstat(src);
	if (st?.type != 'file' || st.size < 64)
		reject('Staged kernel payload is missing.');
	let r = fs.open(src, 'r');
	let w = fs.open(dst, 'w');
	if (!r || !w) {
		if (r) r.close();
		if (w) w.close();
		reject('Cannot open slot-2 sysfs payload channel.');
	}
	let total = 0;
	while (true) {
		let chunk = r.read(4096);
		if (chunk == null) {
			r.close();
			w.close();
			reject('Failed reading staged kernel payload.');
		}
		if (length(chunk) == 0)
			break;
		if (w.write(chunk) != length(chunk) || !w.flush()) {
			let err = fs.error() ?? 'write/flush failed';
			r.close();
			w.close();
			reject('Failed streaming kernel payload to slot2_image: ' + err);
		}
		total += length(chunk);
	}
	r.close();
	if (!w.close())
		reject('Failed closing slot2_image: ' + (fs.error() ?? 'close failed'));
	if (total != st.size)
		reject('Incomplete kernel payload transfer to slot2_image.');
	return st.size;
}

function write_sysfs_commit(path) {
	let f = fs.open(path, 'w');
	if (!f)
		reject('Cannot open slot2_commit: ' + (fs.error() ?? 'open failed'));
	let wrote = f.write('commit\n');
	let err = wrote != 7 ? (fs.error() ?? 'short write') : null;
	if (!err && !f.flush())
		err = fs.error() ?? 'flush failed';
	if (!f.close() && !err)
		err = fs.error() ?? 'close failed';
	if (err) {
		let st_raw = trim(fs.readfile(slot2_state_path, 4096) ?? '');
		reject('Kernel slot-2 commit request failed: ' + err + ' state=' + st_raw);
	}
}

let binding;
try {
	binding = json(fs.readfile(stage2_binding_path, 4096) ?? '');
} catch (error) {
	reject('Cannot read the upgrade handoff binding.');
}

let data_flags_path = find_data_flags_path();
let state;
try {
	state = json(fs.readfile(data_state_path, 4096) ?? '');
} catch (error) {
	reject('Cannot read the storage partition state.');
}

if (length(ARGV) != 2 || binding?.image != ARGV[0] || binding.command != ARGV[1] ||
    !(binding.command in ['z500-slot2-commit', 'z500-kexec-handoff', 'z500-kexec-preview']) ||
    binding.mode != 'z500-data' ||
    type(binding.boot) != 'string' || !match(binding.boot, /^[a-f0-9-]{36}$/) ||
    binding.generation !== 0 ||
    fs.readfile(boot_id_path, 64) != binding.boot + '\n')
	reject('The upgrade handoff does not match this boot.');

let ro_ok = state?.role == 'Z500_DATA_PARTITION' && state.active === 0 && state.error === 0 &&
            ((state.writable === 1 && state.quiesced === 1) ||
             (state.writable === 0 && state.quiesced === 0));
if (!ro_ok || !data_flags_path || fs.readfile(data_flags_path, 32) != '0x0\n')
	reject('The data partition must be quiesced before the handoff.');

if (binding.command == 'z500-slot2-commit') {
	if (type(binding.kernel_sha256) != 'string' || !match(binding.kernel_sha256, /^[0-9a-f]{64}$/))
		reject('Missing kernel SHA-256 in slot-2 binding.');
	let proc = fs.popen(sha256_bin + ' ' + shquote(staged_uimage_path), 'r');
	if (!proc)
		reject('Cannot verify staged kernel SHA-256.');
	let line = proc.read(256) ?? '';
	let rc = proc.close();
	if (rc != 0 || line != binding.kernel_sha256 + '  ' + staged_uimage_path + '\n')
		reject('Staged kernel payload differs from verified metadata.');

	let staged_bytes = stream_to_sysfs(staged_uimage_path, slot2_image_path);
	let raw_pre = trim(fs.readfile(slot2_state_path, 4096) ?? '');
	let s2_pre = null;
	try {
		s2_pre = json(raw_pre);
	} catch (err) {
		s2_pre = null;
	}
	if (type(s2_pre?.image_bytes) == 'int' && s2_pre.image_bytes !== staged_bytes)
		reject('slot2_image transfer mismatch: expected=' + staged_bytes + ' state=' + raw_pre);
	write_sysfs_commit(slot2_commit_path);

	let s2;
	try {
		s2 = json(fs.readfile(slot2_state_path, 4096) ?? '');
	} catch (err) {
		reject('Could not read slot-2 updater state.');
	}
	if (s2?.complete !== 1 || s2.gate_closed !== 1 || s2.error !== 0 ||
	    s2.cleanup_error !== 0 || !(s2.protected_verified in [53, 161]) || s2.erases !== 29)
		reject('Slot-2 commit verification failed: ' + sprintf('%J', s2));

	print('Z500_SYSUPGRADE_SLOT2_COMMITTED ' + sprintf('%J', s2) + '\n');
	system([reboot_bin]);
	reject('The reboot request returned to the source kernel.');
}

if (fs.readfile(kexec_loaded_path, 16) != '1\n')
	reject('The verified RAM target is not loaded.');

print('Z500_SYSUPGRADE_STAGE2_ACCEPTED\n');
system([kexec_bin, '-e']);
reject('The kexec request returned to the source kernel.');
