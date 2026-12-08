#!/usr/bin/ucode
// SPDX-License-Identifier: MIT
// Invalidates Slot 2 version block (block 383) after verifying Slot 1 intact, restoring Stock Linux 4.1.25.
'use strict';

import * as fs from 'fs';

const data_state_path = '/sys/bus/spi/devices/spi0.0/data_state';
const slot2_state_path = '/sys/bus/spi/devices/spi0.0/slot2_state';
const slot2_invalidate_path = '/sys/bus/spi/devices/spi0.0/slot2_invalidate';
const maintenance_bin = '/usr/sbin/z500-maintenance';
const reboot_bin = '/usr/libexec/z500/reboot-now';

function fail(msg, code) {
	warn(msg + '\n');
	exit(code ?? 1);
}

let yes = false;
let no_reboot = false;
for (let a in ARGV) {
	if (a == '-y') yes = true;
	else if (a == '--no-reboot') no_reboot = true;
	else if (a == '-h' || a == '--help') {
		print('Usage: z500-restore-stock -y [--no-reboot]\n');
		exit(0);
	} else {
		fail('Unsupported option: ' + a, 2);
	}
}

if (!yes)
	fail('Refusing to restore stock Slot 1 without -y confirmation.', 2);

if (fs.lstat(slot2_invalidate_path)?.type != 'file')
	fail('slot2_invalidate interface is unavailable in this kernel.');

let dstate;
try {
	dstate = json(fs.readfile(data_state_path, 4096) ?? '');
} catch (e) {
	fail('Cannot read data_state.');
}

if (dstate?.active === 1) {
	if (system([maintenance_bin, 'seal']) != 0)
		fail('Could not quiesce data partition before stock restore.');
}

let f = fs.open(slot2_invalidate_path, 'w');
if (!f)
	fail('Cannot open slot2_invalidate.');
let wrote = f.write('invalidate-to-stock\n');
let err = (wrote != 20) ? (fs.error() ?? 'short write') : null;
if (!err && !f.flush())
	err = fs.error() ?? 'flush failed';
if (!f.close() && !err)
	err = fs.error() ?? 'close failed';

let s2;
try {
	s2 = json(fs.readfile(slot2_state_path, 4096) ?? '');
} catch (e) {
	s2 = null;
}

if (err || s2?.complete !== 1 || s2.gate_closed !== 1 || s2.error !== 0 ||
    s2.cleanup_error !== 0 || s2.erases !== 1 || !(s2.protected_verified in [53, 161]))
	fail('Slot-2 invalidation failed (Slot 2 untouched or Slot 1 corrupt): ' + (err ?? '') + ' ' + sprintf('%J', s2));

print('Z500_RESTORE_STOCK_OK ' + sprintf('%J', s2) + '\n');
if (!no_reboot)
	system([reboot_bin]);
exit(0);
