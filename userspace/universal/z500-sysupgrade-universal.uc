#!/usr/bin/ucode
// SPDX-License-Identifier: MIT
'use strict';

import * as fs from 'fs';

const validate_bin = '/usr/libexec/validate_firmware_image';
const trusted_digest_path = '/etc/z500/trusted-sysupgrade.sha256';
const pubkey_path = '/etc/z500/sysupgrade.pub';
const handoff_path = '/tmp/z500-sysupgrade-handoff.json';
const state_path = '/sys/bus/spi/devices/spi0.0/package_state';
const data_state_path = '/sys/bus/spi/devices/spi0.0/data_state';
const slot2_commit_path = '/sys/bus/spi/devices/spi0.0/slot2_commit';
const boot_path = '/proc/sys/kernel/random/boot_id';
const mount_path = '/proc/1/mountinfo';
const kexec_loaded_path = '/sys/kernel/kexec_loaded';
const ubus_bin = '/bin/ubus';
const busybox_bin = '/bin/busybox';
const upgraded_bin = '/usr/libexec/z500/upgraded';
const stage2_bin = '/usr/libexec/z500/upgrade-stage2';
const upgrade_check_bin = '/usr/sbin/z500-upgrade-check';
const maintenance_bin = '/usr/sbin/z500-maintenance';
const sha256_bin = '/usr/libexec/z500-upgrade-check/sha256sum';
const reboot_bin = '/usr/libexec/z500/reboot-now';
const data_quiesce_bin = '/usr/libexec/z500/data-quiesce';
const kexec_bin = '/usr/sbin/kexec';

const expected_valid = '{"valid":true,"forceable":false,"allow_backup":false}\n';
const digest_pattern = /^[0-9a-f]{64}$/;
const uuid_pattern = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;

function usage() {
	print('Usage: sysupgrade [-T|--test] [-b FILE] [-r FILE] [-n] [-v] IMAGE\n');
}

function fail(message, code) {
	warn(message + '\n');
	exit(code ?? 1);
}

function shquote(value) {
	return "'" + replace(value, "'", "'\\''") + "'";
}

function read_trimmed(path, limit) {
	return trim(fs.readfile(path, limit ?? 256) ?? '');
}

function verify_sealed_mounts(pkg_source) {
	let raw = fs.readfile(mount_path, 65536) ?? '';
	let tmp_ok = 0;
	let root_ok = 0;
	let pkg_ok = 0;
	for (let line in split(raw, '\n')) {
		let f = split(line, ' ');
		let sep = index(f, '-');
		if (sep < 6)
			continue;
		let fstype = f[sep + 1] ?? '';
		let source = f[sep + 2] ?? '';
		let fsopts = split(f[sep + 3] ?? '', ',');
		let mntopts = split(f[5] ?? '', ',');
		if (f[4] == '/tmp' && fstype == 'tmpfs')
			tmp_ok++;
		if (mntopts[0] != 'ro' || fsopts[0] != 'ro')
			continue;
		if (f[4] == '/' && fstype == 'overlay' &&
		    index(fsopts, 'upperdir=/.z5-boot/package/rootfs_data/upper') >= 0)
			root_ok++;
		if (f[4] == '/.z5-packages' && fstype == 'ubifs' && source == pkg_source)
			pkg_ok++;
	}
	return tmp_ok >= 1 && root_ok == 1 && pkg_ok == 1;
}

function copy_regular(src, dst, mode) {
	let st = fs.lstat(src);
	if (st?.type != 'file' || st.size < 0)
		die('Missing required regular file: ' + src);
	let reader = fs.open(src, 'r');
	if (!reader)
		die('Cannot open source file: ' + src);
	let writer = fs.open(dst, 'w', mode);
	if (!writer) {
		reader.close();
		die('Cannot open staged target: ' + dst);
	}
	let copied = 0;
	while (true) {
		let chunk = reader.read(65536);
		if (chunk == null) {
			reader.close();
			writer.close();
			die('Read error while staging: ' + src);
		}
		if (length(chunk) == 0)
			break;
		let written = writer.write(chunk);
		if (written != length(chunk)) {
			reader.close();
			writer.close();
			die('Write error while staging: ' + dst);
		}
		copied += written;
	}
	reader.close();
	writer.close();
	if (copied != st.size || !fs.chmod(dst, mode))
		die('Staged file size or mode mismatch: ' + dst);
}

function write_exact(path, content, mode) {
	if (fs.writefile(path, content) != length(content) || !fs.chmod(path, mode))
		die('Cannot write staged file: ' + path);
}

function cleanup_prefix(prefix, mounted) {
	if (length(mounted) > 0) {
		fs.unlink(prefix + '/firmware.uImage');
		fs.unlink(prefix + '/etc/z500-sysupgrade-stage2.json');
		return;
	}
	system([busybox_bin, 'rm', '-rf', prefix]);
}

function read_package_state() {
	try {
		return json(fs.readfile(state_path, 4096) ?? '');
	} catch (err) {
		return null;
	}
}

function find_data_dev() {
	for (let i = 0; i < 16; i++) {
		let base = '/sys/class/mtd/mtd' + i + '/';
		if (read_trimmed(base + 'name', 32) == 'z500-data') {
			let ubi_dev = null;
			for (let u = 0; u < 8; u++) {
				if (read_trimmed('/sys/class/ubi/ubi' + u + '/mtd_num', 16) == '' + i) {
					ubi_dev = 'ubi' + u;
					break;
				}
			}
			return { media: base, flags: base + 'flags', ubi_dev, pkg_source: ubi_dev ? (ubi_dev + ':z500-data') : null };
		}
	}
	return null;
}

const data_dev = find_data_dev();

function read_data_state() {
	try {
		return json(fs.readfile(data_state_path, 4096) ?? '');
	} catch (err) {
		return null;
	}
}

function data_state_sealed(state) {
	return type(state) == 'object' && state.role == 'Z500_DATA_PARTITION' &&
	       state.active === 0 && state.error === 0 &&
	       ((state.writable === 1 && state.quiesced === 1) ||
	        (state.writable === 0 && state.quiesced === 0)) &&
	       data_dev?.flags && data_dev?.pkg_source &&
	       fs.readfile(data_dev.flags, 32) == '0x0\n' &&
	       verify_sealed_mounts(data_dev.pkg_source);
}

function zero_bytes(n) {
	let out = '';
	let chunk = chr(0);
	while (length(out) < n) {
		if (length(out) * 2 <= n && length(out) > 0)
			out += out;
		else
			out += chunk;
	}
	return substr(out, 0, n);
}

function pad_field(s, width) {
	if (length(s) >= width)
		return substr(s, 0, width);
	return s + zero_bytes(width - length(s));
}

function cstr_slice(buf, offset, width) {
	let raw = substr(buf, offset, width);
	let nul = index(raw, '\x00');
	return (nul >= 0) ? substr(raw, 0, nul) : raw;
}

function parse_octal(s) {
	let trimmed = trim(s);
	if (length(trimmed) == 0)
		return 0;
	let val = 0;
	for (let i = 0; i < length(trimmed); i++) {
		let c = ord(trimmed, i);
		if (c < 48 || c > 55)
			return null;
		val = val * 8 + (c - 48);
	}
	return val;
}

function build_ustar_header(relpath, mode, size, mtime, typeflag, linkname) {
	let name = relpath;
	let prefix = '';
	if (length(relpath) > 100) {
		let split_at = -1;
		for (let i = length(relpath) - 1; i > 0; i--) {
			if (substr(relpath, i, 1) == '/' && i <= 155 && (length(relpath) - i - 1) <= 100) {
				split_at = i;
				break;
			}
		}
		if (split_at < 0)
			fail('Archive path too long for USTAR header: ' + relpath);
		prefix = substr(relpath, 0, split_at);
		name = substr(relpath, split_at + 1);
	}
	if (length(linkname) > 100)
		fail('Symlink target too long for USTAR header: ' + relpath);

	let hdr =
		pad_field(name, 100) +
		sprintf('%07o', mode & 07777) + '\x00' +
		'0000000\x00' +
		'0000000\x00' +
		sprintf('%011o', size) + '\x00' +
		sprintf('%011o', mtime) + '\x00' +
		'        ' +
		typeflag +
		pad_field(linkname, 100) +
		'ustar\x00' +
		'00' +
		pad_field('root', 32) +
		pad_field('root', 32) +
		'0000000\x00' +
		'0000000\x00' +
		pad_field(prefix, 155) +
		zero_bytes(12);

	let sum = 0;
	for (let i = 0; i < 512; i++)
		sum += ord(hdr, i);
	return substr(hdr, 0, 148) + sprintf('%06o', sum) + '\x00 ' + substr(hdr, 156);
}

function collect_backup_tree(abs_dir, out_list) {
	let st = fs.lstat(abs_dir);
	if (!st || st.type != 'directory')
		return;
	push(out_list, { abs: abs_dir, rel: substr(abs_dir, 1) + '/', type: '5', st });
	let entries = fs.lsdir(abs_dir);
	if (!entries)
		return;
	sort(entries);
	for (let name in entries) {
		if (name == '.' || name == '..')
			continue;
		let full = abs_dir + '/' + name;
		let est = fs.lstat(full);
		if (!est)
			continue;
		if (est.type == 'directory')
			collect_backup_tree(full, out_list);
		else if (est.type == 'file')
			push(out_list, { abs: full, rel: substr(full, 1), type: '0', st: est });
		else if (est.type == 'symlink')
			push(out_list, { abs: full, rel: substr(full, 1), type: '2', st: est });
	}
}

function run_backup(dest_path, is_verbose) {
	let items = [];
	for (let root_dir in ['/etc/config', '/etc/z500', '/etc/apk/keys', '/etc/dropbear'])
		collect_backup_tree(root_dir, items);
	if (length(items) == 0)
		fail('No configuration files found to back up.');

	let out = fs.open(dest_path, 'w', 0600);
	if (!out)
		fail('Cannot open backup destination: ' + dest_path);

	let files = 0;
	for (let item in items) {
		let size = (item.type == '0') ? item.st.size : 0;
		let linkname = (item.type == '2') ? (fs.readlink(item.abs) ?? '') : '';
		let hdr = build_ustar_header(item.rel, item.st.mode ?? 0644, size, item.st.mtime ?? 0, item.type, linkname);
		if (out.write(hdr) != 512) {
			out.close();
			fail('Failed writing USTAR header for ' + item.rel);
		}
		if (item.type == '0' && size > 0) {
			let r = fs.open(item.abs, 'r');
			if (!r) {
				out.close();
				fail('Cannot open file for backup: ' + item.abs);
			}
			let rem = size;
			while (rem > 0) {
				let chunk = r.read(rem > 65536 ? 65536 : rem);
				if (chunk == null || length(chunk) == 0) {
					r.close();
					out.close();
					fail('Short read backing up: ' + item.abs);
				}
				if (out.write(chunk) != length(chunk)) {
					r.close();
					out.close();
					fail('Write error backing up: ' + item.abs);
				}
				rem -= length(chunk);
			}
			r.close();
			let pad = (512 - (size % 512)) % 512;
			if (pad > 0 && out.write(zero_bytes(pad)) != pad) {
				out.close();
				fail('Write error padding: ' + item.abs);
			}
		}
		if (item.type == '0')
			files++;
		if (is_verbose)
			warn(item.rel + '\n');
	}
	if (out.write(zero_bytes(1024)) != 1024 || !out.flush() || !out.close())
		fail('Failed finalizing backup archive: ' + dest_path);
	return files;
}

function safe_relpath(raw_path, is_dir) {
	if (length(raw_path) == 0 || index(raw_path, '\x00') >= 0 || index(raw_path, '\\') >= 0 ||
	    substr(raw_path, 0, 1) == '/')
		return null;
	let clean = raw_path;
	while (length(clean) > 0 && substr(clean, length(clean) - 1, 1) == '/')
		clean = substr(clean, 0, length(clean) - 1);
	if (length(clean) == 0)
		return is_dir ? null : null;
	let parts = split(clean, '/');
	for (let p in parts) {
		if (length(p) == 0 || p == '.' || p == '..')
			return null;
	}
	if (parts[0] != 'etc' || length(parts) < 2)
		return null;
	if (!(parts[1] in ['config', 'z500', 'apk', 'dropbear']))
		return null;
	if (parts[1] == 'apk' && (length(parts) < 3 || parts[2] != 'keys'))
		return null;
	return clean;
}

function ensure_dir_chain(abs_dir, mode) {
	let parts = split(substr(abs_dir, 1), '/');
	let cur = '';
	for (let p in parts) {
		cur += '/' + p;
		let st = fs.lstat(cur);
		if (!st) {
			if (!fs.mkdir(cur, mode ?? 0755))
				fail('Cannot create directory during restore: ' + cur);
		} else if (st.type != 'directory') {
			fail('Non-directory conflicts with restore path: ' + cur);
		}
	}
}

function run_restore(src_path, is_verbose) {
	let st = fs.lstat(src_path);
	if (st?.type != 'file' || st.size < 1024 || (st.size % 512) != 0)
		fail('Backup archive must be a valid 512-byte blocked USTAR file.');
	let reader = fs.open(src_path, 'r');
	if (!reader)
		fail('Cannot open backup archive: ' + src_path);

	let zero_block = zero_bytes(512);
	let zero_seen = 0;
	let restored = 0;
	while (true) {
		let hdr = reader.read(512);
		if (hdr == null) {
			reader.close();
			fail('Read error reading backup archive.');
		}
		if (length(hdr) == 0)
			break;
		if (length(hdr) != 512) {
			reader.close();
			fail('Truncated USTAR header.');
		}
		if (hdr == zero_block) {
			zero_seen++;
			if (zero_seen >= 2)
				break;
			continue;
		}
		zero_seen = 0;
		let magic = substr(hdr, 257, 6);
		if (magic != 'ustar\x00' && magic != 'ustar ') {
			reader.close();
			fail('Unsupported archive format (expected POSIX USTAR).');
		}
		let recorded_sum = parse_octal(cstr_slice(hdr, 148, 8));
		let hdr_check = substr(hdr, 0, 148) + '        ' + substr(hdr, 156);
		let actual_sum = 0;
		for (let i = 0; i < 512; i++)
			actual_sum += ord(hdr_check, i);
		if (recorded_sum == null || recorded_sum != actual_sum) {
			reader.close();
			fail('USTAR header checksum verification failed.');
		}

		let name = cstr_slice(hdr, 0, 100);
		let prefix_part = cstr_slice(hdr, 345, 155);
		let rel_raw = (length(prefix_part) > 0) ? (prefix_part + '/' + name) : name;
		let typeflag = substr(hdr, 156, 1);
		if (typeflag == '\x00')
			typeflag = '0';
		if (!(typeflag in ['0', '2', '5'])) {
			reader.close();
			fail('Unsupported USTAR entry type: ' + typeflag);
		}
		let clean_rel = safe_relpath(rel_raw, typeflag == '5');
		if (!clean_rel) {
			reader.close();
			fail('Unsafe or disallowed restore path in archive: ' + rel_raw);
		}
		let mode = parse_octal(cstr_slice(hdr, 100, 8));
		let size = parse_octal(cstr_slice(hdr, 124, 12));
		if (mode == null || size == null || size < 0 || size > 16777216) {
			reader.close();
			fail('Invalid mode or size in USTAR header for ' + clean_rel);
		}

		let abs_target = '/' + clean_rel;
		if (typeflag == '5') {
			ensure_dir_chain(abs_target, mode);
		} else {
			let slash = rindex(abs_target, '/');
			if (slash > 0)
				ensure_dir_chain(substr(abs_target, 0, slash), 0755);
			let tmp_target = abs_target + '.z5restore';
			fs.unlink(tmp_target);
			if (typeflag == '2') {
				let target_link = cstr_slice(hdr, 157, 100);
				if (length(target_link) == 0 || index(target_link, '\x00') >= 0) {
					reader.close();
					fail('Invalid symlink target in archive: ' + clean_rel);
				}
				if (!fs.symlink(target_link, tmp_target) || !fs.rename(tmp_target, abs_target)) {
					fs.unlink(tmp_target);
					reader.close();
					fail('Failed restoring symlink: ' + abs_target);
				}
			} else {
				let w = fs.open(tmp_target, 'w', mode & 0777);
				if (!w) {
					reader.close();
					fail('Cannot stage restored file: ' + abs_target);
				}
				let rem = size;
				while (rem > 0) {
					let chunk = reader.read(rem > 65536 ? 65536 : rem);
					if (chunk == null || length(chunk) == 0 || w.write(chunk) != length(chunk)) {
						w.close();
						fs.unlink(tmp_target);
						reader.close();
						fail('Failed writing restored file: ' + abs_target);
					}
					rem -= length(chunk);
				}
				if (!w.flush() || !w.close() || !fs.chmod(tmp_target, mode & 0777) ||
				    !fs.rename(tmp_target, abs_target)) {
					fs.unlink(tmp_target);
					reader.close();
					fail('Failed committing restored file: ' + abs_target);
				}
				let pad = (512 - (size % 512)) % 512;
				if (pad > 0) {
					let skip = reader.read(pad);
					if (skip == null || length(skip) != pad) {
						reader.close();
						fail('Truncated padding after file: ' + clean_rel);
					}
				}
			}
			restored++;
		}
		if (is_verbose)
			warn(clean_rel + '\n');
	}
	reader.close();
	return restored;
}

let test_only = false;
let verbose = false;
let end_opts = false;
let backup_path = null;
let restore_path = null;
let image = null;

for (let i = 0; i < length(ARGV); i++) {
	let arg = ARGV[i];
	if (!end_opts && arg == '--') {
		end_opts = true;
		continue;
	}
	if (!end_opts && (arg == '-h' || arg == '--help')) {
		usage();
		exit(0);
	}
	if (!end_opts && (arg == '-T' || arg == '--test')) {
		test_only = true;
		continue;
	}
	if (!end_opts && arg == '-b') {
		if (i + 1 >= length(ARGV) || length(ARGV[i + 1]) == 0)
			fail('Option -b requires a backup file path.', 2);
		backup_path = ARGV[++i];
		continue;
	}
	if (!end_opts && arg == '-r') {
		if (i + 1 >= length(ARGV) || length(ARGV[i + 1]) == 0)
			fail('Option -r requires a backup file path.', 2);
		restore_path = ARGV[++i];
		continue;
	}
	if (!end_opts && arg == '-n') {
		continue;
	}
	if (!end_opts && arg == '-v') {
		verbose = true;
		continue;
	}
	if (!end_opts && substr(arg, 0, 1) == '-' && length(arg) > 1) {
		if (arg == '-F' || arg == '--force' || arg == '-f' ||
		    arg == '-c' || arg == '-o' || arg == '-u')
			fail('Unsupported option on Z500: ' + arg, 2);
		fail('Unsupported sysupgrade option: ' + arg, 2);
	}
	if (image != null)
		fail('Usage: sysupgrade [-T|--test] [-b FILE] [-r FILE] [-n] [-v] IMAGE', 2);
	image = arg;
}

if (backup_path != null || restore_path != null) {
	if (backup_path != null && restore_path != null)
		fail('Cannot combine -b and -r in one invocation.', 2);
	if (test_only || image != null)
		fail('Usage: sysupgrade -b FILE | sysupgrade -r FILE', 2);
	if (backup_path != null) {
		run_backup(backup_path, verbose);
		exit(0);
	}
	run_restore(restore_path, verbose);
	exit(0);
}

if (image == null || length(image) == 0 || index(image, '\x00') >= 0)
	fail('Usage: sysupgrade [-T|--test] [-b FILE] [-r FILE] [-n] [-v] IMAGE', 2);

if (test_only) {
	let proc = fs.popen(validate_bin + ' ' + shquote(image), 'r');
	if (!proc)
		fail('The firmware image failed validation.');
	let out = proc.read(512) ?? '';
	let rc = proc.close();
	if (rc == 0 && out == expected_valid)
		exit(0);
	fail('The firmware image failed validation.');
}

let img_stat = fs.lstat(image);
if (img_stat?.type != 'file' || img_stat.size <= 0)
	fail('Expected a regular firmware image file.');

if (verbose)
	warn('Validating firmware image via procd...\n');

let val_proc = fs.popen(
	ubus_bin + ' call system validate_firmware_image ' + shquote(sprintf('%J', { path: image })),
	'r'
);
if (!val_proc)
	fail('Could not invoke procd validate_firmware_image.');
let val_out = val_proc.read(1024) ?? '';
let val_rc = val_proc.close();
let val_json;
try {
	val_json = json(val_out);
} catch (err) {
	val_json = null;
}
if (val_rc != 0 || val_json?.valid !== true || val_json.forceable !== false || val_json.allow_backup !== false)
	fail('The firmware image failed procd validation.');

let boot = read_trimmed(boot_path, 64);
if (!match(boot, uuid_pattern))
	fail('Could not read the current boot identity.');

let kexec_handoff = (fs.readfile(kexec_loaded_path, 16) == '1\n' && fs.lstat(handoff_path)?.type == 'file');
let direct_mode = !kexec_handoff && (fs.lstat(slot2_commit_path)?.type == 'file');
let stage2_binding = null;

let prefix = fs.mkdtemp('/tmp/z500-sysupgrade-root-XXXXXX');
if (!prefix || !fs.chmod(prefix, 0700))
	fail('Could not allocate a private sysupgrade staging prefix.');

let data_mode = (data_dev != null && data_dev.ubi_dev != null);
let mounted = [];
try {
	let state = data_mode ? read_data_state() : read_package_state();
	if (direct_mode) {
		if (fs.lstat(pubkey_path)?.type != 'file')
			die('Sysupgrade public key is missing.');

		if (verbose)
			warn('Extracting signed kernel payload...\n');
		let staged_uimage = prefix + '/firmware.uImage';
		let chk_proc = fs.popen(
			upgrade_check_bin + ' ' + shquote(image) + ' --extract-kernel ' + shquote(staged_uimage),
			'r'
		);
		if (!chk_proc)
			die('Could not invoke z500-upgrade-check.');
		let chk_out = chk_proc.read(4096) ?? '';
		let chk_rc = chk_proc.close();
		let chk_json;
		try {
			chk_json = json(chk_out);
		} catch (err) {
			chk_json = null;
		}
		if (chk_rc != 0 || chk_json?.auth != 'usign' ||
		    !match(chk_json?.kernel?.sha256 ?? '', digest_pattern) ||
		    fs.lstat(staged_uimage)?.type != 'file')
			die('Signed kernel extraction failed.');

		if (state?.active === 1) {
			if (verbose)
				warn('Sealing persistent storage before upgrade...\n');
			if (system([maintenance_bin, 'seal']) != 0)
				die('Could not seal storage before upgrade.');
			state = data_mode ? read_data_state() : read_package_state();
		}
		if (data_mode) {
			if (!data_state_sealed(state))
				die('The data partition must be quiesced before sysupgrade.');
		} else {
			let dstate = read_data_state();
			if (dstate?.active === 1) {
				if (!fs.access(data_quiesce_bin, 'x') || system([data_quiesce_bin]) != 0)
					die('Could not quiesce auxiliary z500-data partition.');
			}
			if (type(state) != 'object' || state.opened !== 1 || state.users !== 1 ||
			    state.active !== 0 || state.closed !== 1 || state.journal_open !== 1 ||
			    state.journal_sealed !== 1 || state.error !== 0 || state.cleanup_error !== 0 ||
			    type(state.generation) != 'int' || state.generation < 1 ||
			    type(state.erases) != 'int' || type(state.programs) != 'int' ||
			    state.erases < 0 || state.programs < 0 ||
			    state.erase_attempts !== state.erases || state.program_attempts !== state.programs ||
			    true)
				die('The package volume must be sealed before sysupgrade.');
		}

		stage2_binding = {
			image,
			kernel_sha256: chk_json.kernel.sha256,
			boot,
			mode: data_mode ? 'z500-data' : 'z500-packages',
			generation: data_mode ? 0 : state.generation,
			command: 'z500-slot2-commit',
		};
	} else {
		let expected_digest = null;
		if (fs.lstat(pubkey_path)?.type == 'file') {
			let sum_proc = fs.popen(sha256_bin + ' ' + shquote(image), 'r');
			let sum_out = sum_proc ? (sum_proc.read(256) ?? '') : '';
			let sum_rc = sum_proc ? sum_proc.close() : 1;
			let parts = split(trim(sum_out), '  ');
			if (sum_rc != 0 || length(parts) != 2 || parts[1] != image || !match(parts[0], digest_pattern))
				die('Could not compute image SHA-256 for kexec handoff.');
			expected_digest = parts[0];
		} else {
			let pinned_digest = read_trimmed(trusted_digest_path, 128);
			if (!match(pinned_digest, digest_pattern))
				die('Trusted sysupgrade digest is missing or invalid.');
			expected_digest = pinned_digest;
		}

		if (data_mode) {
			if (!data_state_sealed(state))
				die('The data partition must be quiesced and archived before sysupgrade.');
		} else {
			if (type(state) != 'object' || state.opened !== 1 || state.users !== 1 ||
			    state.active !== 0 || state.closed !== 1 || state.journal_open !== 1 ||
			    state.journal_sealed !== 1 || state.error !== 0 || state.cleanup_error !== 0 ||
			    type(state.generation) != 'int' || state.generation < 1 ||
			    type(state.erases) != 'int' || type(state.programs) != 'int' ||
			    state.erases < 0 || state.programs < 0 ||
			    state.erase_attempts !== state.erases || state.program_attempts !== state.programs ||
			    true)
				die('The package volume must be sealed and archived before sysupgrade.');
		}

		if (fs.readfile(kexec_loaded_path, 16) != '1\n')
			die('No verified RAM updater is loaded via kexec. Prepare and load the bound RAM updater before running sysupgrade.');

		let hstat = fs.lstat(handoff_path);
		if (hstat?.type != 'file' || hstat.size <= 0 || hstat.size > 4096 ||
		    hstat.uid !== 0 || (hstat.mode & 0022) !== 0)
			die('The sysupgrade handoff binding file is missing or unsafe.');

		let handoff;
		try {
			handoff = json(fs.readfile(handoff_path, 4097) ?? '');
		} catch (err) {
			handoff = null;
		}
		if (type(handoff) != 'object' || handoff.boot !== boot ||
		    (!data_mode && handoff.generation !== state.generation) ||
		    handoff.image !== image || handoff.image_sha256 !== expected_digest ||
		    !(handoff.command in ['z500-kexec-handoff', 'z500-kexec-preview']))
			die('The sysupgrade handoff binding does not match this boot, generation, or image.');

		stage2_binding = {
			image,
			boot,
			mode: data_mode ? 'z500-data' : 'z500-packages',
			generation: data_mode ? 0 : state.generation,
			command: handoff.command,
		};
	}

	if (verbose)
		warn('Staging self-contained sysupgrade prefix...\n');

	for (let d in ['bin', 'sbin', 'lib', 'lib/upgrade', 'usr', 'usr/bin', 'usr/sbin',
	               'usr/lib', 'usr/lib/ucode', 'usr/libexec', 'usr/libexec/z500',
	               'usr/libexec/z500-upgrade-check', 'etc', 'proc', 'sys', 'dev']) {
		if (!fs.mkdir(prefix + '/' + d, 0700))
			die('Cannot create staged directory: ' + d);
	}

	copy_regular('/bin/busybox', prefix + '/bin/busybox', 0700);
	copy_regular('/lib/libc.so', prefix + '/lib/libc.so', 0700);
	if (fs.lstat('/lib/libgcc_s.so.1')?.type == 'file')
		copy_regular('/lib/libgcc_s.so.1', prefix + '/lib/libgcc_s.so.1', 0700);
	copy_regular('/usr/bin/ucode', prefix + '/usr/bin/ucode', 0700);
	copy_regular(upgraded_bin, prefix + '/sbin/upgraded.real', 0700);
	copy_regular(stage2_bin, prefix + '/lib/upgrade/stage2', 0700);
	if (direct_mode) {
		if (!fs.symlink('/bin/busybox', prefix + '/usr/libexec/z500-upgrade-check/sha256sum')) die('Cannot link staged sha256sum.');
		copy_regular(reboot_bin, prefix + '/usr/libexec/z500/reboot-now', 0700);
	} else {
		copy_regular(kexec_bin, prefix + '/usr/sbin/kexec', 0700);
	}

	copy_regular('/usr/lib/libucode.so.20230711', prefix + '/usr/lib/libucode.so.20230711', 0600);
	copy_regular('/usr/lib/libjson-c.so.5.5.0', prefix + '/usr/lib/libjson-c.so.5.5.0', 0600);
	copy_regular('/usr/lib/ucode/fs.so', prefix + '/usr/lib/ucode/fs.so', 0600);
	copy_regular('/usr/lib/libubox.so.20260721', prefix + '/usr/lib/libubox.so.20260721', 0600);

	write_exact(
		prefix + '/sbin/upgraded',
		'#!/bin/sh\ncd / || exit 1\nexec /sbin/upgraded.real "$@" >/dev/console 2>&1\n',
		0700
	);
	write_exact(
		prefix + '/etc/z500-sysupgrade-stage2.json',
		sprintf('%J\n', stage2_binding),
		0600
	);

	if (!fs.symlink('busybox', prefix + '/bin/sh') ||
	    !fs.symlink('libc.so', prefix + '/lib/ld-musl-arm.so.1') ||
	    !fs.symlink('libjson-c.so.5.5.0', prefix + '/usr/lib/libjson-c.so.5'))
		die('Cannot create staged symlinks.');

	let sysfs_mode = direct_mode ? 'rw' : 'ro';
	for (let m in [['proc', 'proc', 'ro'], ['sysfs', 'sys', sysfs_mode], ['devtmpfs', 'dev', 'ro']]) {
		let target = prefix + '/' + m[1];
		if (system([busybox_bin, 'mount', '-t', m[0], '-o', m[2], m[0], target]) != 0)
			die('Cannot mount ' + m[0] + ' into staged prefix.');
		push(mounted, target);
	}

	if (fs.readfile(prefix + boot_path, 64) != boot + '\n')
		die('Staged boot identity verification failed.');
	if (fs.lstat(prefix + '/dev/console')?.type != 'char')
		die('Staged /dev/console is unavailable.');
	for (let exe in ['/sbin/upgraded', '/sbin/upgraded.real', '/usr/bin/ucode', '/lib/ld-musl-arm.so.1']) {
		if (!fs.access(prefix + exe, 'x'))
			die('Staged executable lacks execute permission: ' + exe);
	}
} catch (err) {
	cleanup_prefix(prefix, mounted);
	fail(err.message ?? 'Failed to stage sysupgrade prefix.');
}

if (verbose)
	warn('Dispatching procd system.sysupgrade...\n');

let rpc = sprintf('%J', { path: image, prefix, command: stage2_binding.command, options: {} });
let rpc_proc = fs.popen(ubus_bin + ' call system sysupgrade ' + shquote(rpc) + ' 2>&1', 'r');
if (!rpc_proc) {
	cleanup_prefix(prefix, mounted);
	fail('Could not invoke ubus system.sysupgrade.');
}
let rpc_out = rpc_proc.read(512) ?? '';
let rpc_rc = rpc_proc.close();
if (rpc_rc != 0 && index(rpc_out, 'Connection failed') < 0) {
	cleanup_prefix(prefix, mounted);
	fail('procd rejected the sysupgrade request: ' + trim(rpc_out));
}
exit(0);
