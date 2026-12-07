#!/usr/bin/ucode
// SPDX-License-Identifier: MIT
'use strict';

import * as fs from 'fs';

const ubi_mtd_num_path = '/sys/class/ubi/ubi1/mtd_num';
const pkg_mount = '/.z5-packages';
const upper_root = pkg_mount + '/rootfs_data/upper';
const config_upper = upper_root + '/etc/config';

function fail(msg, code) {
	warn(msg + '\n');
	exit(code ?? 1);
}

function read_word(p) {
	return trim(fs.readfile(p, 64) ?? '');
}

function usage() {
	print('Usage: z500-firstboot [--status | --dry-run | --reset-config -y]\n');
}

function walk_rel(base, prefix, out) {
	let st = fs.lstat(base);
	if (!st)
		return;
	let entries = fs.lsdir(base);
	if (!entries)
		return;
	sort(entries);
	for (let name in entries) {
		if (name == '.' || name == '..')
			continue;
		let full = base + '/' + name;
		let rel = (length(prefix) > 0) ? (prefix + '/' + name) : name;
		let est = fs.lstat(full);
		if (!est)
			continue;
		if (est.type == 'directory') {
			walk_rel(full, rel, out);
			push(out, { full, rel: rel + '/', type: 'directory' });
		} else {
			push(out, { full, rel, type: est.type });
		}
	}
}

function clear_children(dir_path) {
	let st = fs.lstat(dir_path);
	if (!st || st.type != 'directory')
		return 0;
	let removed = 0;
	let entries = fs.lsdir(dir_path);
	if (!entries)
		return 0;
	for (let name in entries) {
		if (name == '.' || name == '..')
			continue;
		let full = dir_path + '/' + name;
		let est = fs.lstat(full);
		if (!est)
			continue;
		if (est.type == 'directory') {
			removed += clear_children(full);
			if (!fs.rmdir(full))
				fail('Failed removing directory: ' + full);
		} else {
			if (!fs.unlink(full))
				fail('Failed removing file: ' + full);
		}
		removed++;
	}
	return removed;
}

if (length(ARGV) == 0) {
	usage();
	exit(2);
}

let mode_cmd = null;
let confirmed = false;
for (let arg in ARGV) {
	if (arg == '-h' || arg == '--help') {
		usage();
		exit(0);
	} else if (arg == '--status' || arg == '--dry-run' || arg == '--reset-config') {
		if (mode_cmd != null)
			fail('Specify only one command option.', 2);
		mode_cmd = arg;
	} else if (arg == '-y') {
		confirmed = true;
	} else {
		fail('Unsupported z500-firstboot option: ' + arg, 2);
	}
}

if (mode_cmd == null)
	fail('Missing command option (--status, --dry-run, or --reset-config -y).', 2);

const mtd_num = read_word(ubi_mtd_num_path);
const mode = (mtd_num == '3') ? 'z500-data' : 'z500-packages';
const items = [];
walk_rel(config_upper, 'etc/config', items);

if (mode_cmd == '--status') {
	let st = fs.statvfs(pkg_mount);
	let files = 0;
	for (let it in items)
		if (it.type != 'directory')
			files++;
	print({
		mode,
		upper_path: upper_root,
		config_upper_path: config_upper,
		config_upper_files: files,
		freesize: st?.freesize ?? 0,
		totalsize: st?.totalsize ?? 0,
	}, '\n');
	exit(0);
}

if (mode_cmd == '--dry-run') {
	let targets = [];
	for (let it in items)
		push(targets, it.rel);
	print({
		mode,
		action: 'dry-run',
		config_upper_path: config_upper,
		would_remove: targets,
		preserved: ['installed APKs', '/etc/z500', '/etc/apk', '/var -> /tmp'],
	}, '\n');
	exit(0);
}

if (!confirmed)
	fail('Refusing to reset upper /etc/config without -y confirmation.', 2);

const count = clear_children(config_upper);
print({
	status: 'Z500_FIRSTBOOT_RESET_OK',
	mode,
	removed_entries: count,
	reboot_required: true,
}, '\n');
exit(0);
