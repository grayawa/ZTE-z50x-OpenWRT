// SPDX-License-Identifier: MIT
'use strict';
import * as fs from 'fs';

const data_state_path = '/sys/bus/spi/devices/spi0.0/data_state';
const boot_path = '/proc/sys/kernel/random/boot_id';
const mount_path = '/proc/1/mountinfo';
const reboot_node = '/sys/bus/platform/devices/reboot/';
const reboot_once = '/tmp/z500-maintenance-reboot.requested';
const data_quiesce = '/usr/libexec/z500/data-quiesce';
const ubus = '/bin/ubus';
const action = ARGV[0];

function stop(message) {
	warn(message + '\n');
	exit(1);
}

function read_word(path) {
	return trim(fs.readfile(path) ?? '');
}

function find_data_dev() {
	for (let i = 0; i < 16; i++) {
		let base = '/sys/class/mtd/mtd' + i + '/';
		if (read_word(base + 'name') == 'z500-data') {
			let ubi_dev = null;
			for (let u = 0; u < 8; u++) {
				if (read_word('/sys/class/ubi/ubi' + u + '/mtd_num') == '' + i) {
					ubi_dev = 'ubi' + u;
					break;
				}
			}
			return { media: base, mtd_num: '' + i, ubi_dev };
		}
	}
	return null;
}

function boot_id() {
	const id = read_word(boot_path);
	if (!match(id, /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/))
		stop('Could not read the current boot identity.');
	return id;
}

function mounted(writable, pkg_source) {
	const expected = writable ? 'rw' : 'ro';
	let root = 0, upper = 0;
	for (let line in split(fs.readfile(mount_path) ?? '', '\n')) {
		let f = split(line, ' ');
		let separator = index(f, '-');
		if (separator < 6 || split(f[5], ',')[0] != expected ||
		    split(f[separator + 3] ?? '', ',')[0] != expected)
			continue;
		if (f[4] == '/' && f[separator + 1] == 'overlay' &&
		    index(split(f[separator + 3], ','), 'upperdir=/.z5-boot/package/rootfs_data/upper') >= 0)
			root++;
		if (f[4] == '/.z5-packages' && f[separator + 1] == 'ubifs' && f[separator + 2] == pkg_source)
			upper++;
	}
	return root == 1 && upper == 1;
}

function inspect_data(devinfo) {
	if (!devinfo || !devinfo.ubi_dev)
		stop('Data partition device is unavailable.');
	let state;
	try {
		state = json(fs.readfile(data_state_path) ?? '{}');
	} catch (err) {
		stop('Could not parse the data partition state.');
	}
	if (type(state) != 'object' || state.role != 'Z500_DATA_PARTITION' ||
	    state.error !== 0 || type(state.erases) != 'int' || type(state.programs) != 'int' ||
	    type(state.reads) != 'int' || type(state.corrected) != 'int' ||
	    type(state.uncorrectable) != 'int' || state.erases < 0 || state.programs < 0 ||
	    state.reads < 0 || state.corrected < 0 || state.uncorrectable < 0 ||
	    (state.active !== 0 && state.active !== 1) ||
	    (state.writable !== 0 && state.writable !== 1) ||
	    (state.quiesced !== 0 && state.quiesced !== 1))
		stop('Data partition state is inconsistent or requires recovery.');

	const writable = state.writable === 1 && state.active === 1 && state.quiesced === 0;
	const sealed = state.active === 0 &&
	               ((state.writable === 1 && state.quiesced === 1) ||
	                (state.writable === 0 && state.quiesced === 0));
	const volume = read_word('/sys/class/ubi/' + devinfo.ubi_dev + '/ro_mode');
	const compatible_volume = writable ? volume == '0' : (volume == '0' || volume == '1');
	const pkg_source = devinfo.ubi_dev + ':z500-data';
	if ((!writable && !sealed) || read_word(devinfo.media + 'name') != 'z500-data' ||
	    read_word(devinfo.media + 'size') != '62914560' ||
	    read_word(devinfo.media + 'flags') != (writable ? '0x400' : '0x0') ||
	    !compatible_volume || !mounted(writable, pkg_source))
		stop('The physical data mount and controller state disagree.');

	let st = fs.statvfs('/.z5-packages');
	return {
		mode: 'z500-data',
		mtd: 'mtd' + devinfo.mtd_num,
		ubi: devinfo.ubi_dev,
		state: writable ? 'writable' : 'sealed',
		erases: state.erases,
		programs: state.programs,
		reads: state.reads,
		corrected: state.corrected,
		uncorrectable: state.uncorrectable,
		freesize: st?.freesize ?? 0,
		totalsize: st?.totalsize ?? 0,
	};
}

if (length(ARGV) != 1 || index(['status', 'seal', 'reboot'], action) < 0)
	stop('Use z500-maintenance status, seal, or reboot.');

const devinfo = find_data_dev();
const boot = boot_id();
const previous = inspect_data(devinfo);
if (action == 'status') {
	print(previous, '\n');
	exit(0);
}
if (action == 'reboot' && (fs.stat(reboot_once) || !fs.readlink(reboot_node + 'driver') ||
    fs.readfile(reboot_node + 'of_node/compatible') != 'syscon-reboot\0' || !fs.stat(ubus)))
	stop('Reboot is unavailable or has already been requested during this boot.');

if (previous.state == 'writable') {
	if (!fs.access(data_quiesce, 'x') || system([data_quiesce]))
		stop('The data quiesce hook failed. Reboot request withheld.');
}

const current = inspect_data(devinfo);
if (current.state != 'sealed' || boot_id() != boot)
	stop('Could not verify the seal for this boot. Reboot request withheld.');

print(current, '\n');
if (action == 'reboot') {
	if (!fs.mkdir(reboot_once, 0700))
		stop('Reboot is already pending.');
	if (system([ubus, 'call', 'system', 'reboot']))
		stop('Reboot IPC failed.');
}
