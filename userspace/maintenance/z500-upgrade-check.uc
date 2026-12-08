#!/usr/bin/ucode
// SPDX-License-Identifier: MIT
'use strict';

import * as fs from 'fs';

const board = 'zte,zxhn-z500';
const tar_dir = 'sysupgrade-' + board;
const tar_control = 'BOARD=' + board + '\n';
const max_kernel_bytes = 0x380000 - 32;
const max_image_bytes = 0x380000 + 32768 + 4096 + 24 + 512 + 16;
const digest_pattern = /^[0-9a-f]{64}$/;
const compatible_path = '/sys/firmware/devicetree/base/compatible';
const pubkey_path = '/etc/z500/sysupgrade.pub';
const fwtool_bin = '/usr/libexec/z500-upgrade-check/fwtool';
const usign_bin = '/usr/libexec/z500-upgrade-check/usign';
const sha256_bin = '/usr/libexec/z500-upgrade-check/sha256sum';

function shquote(value) {
	return "'" + replace(value, "'", "'\\''") + "'";
}

function file_sha256(path) {
	let proc = fs.popen(sha256_bin + ' ' + shquote(path), 'r');
	if (!proc)
		die('Could not start sha256sum.');
	let line = proc.read(512) ?? '';
	let rc = proc.close();
	let m = match(line, /^([0-9a-f]{64})  (.+)\n$/);
	if (rc != 0 || !m || m[2] != path)
		die('Could not compute SHA-256 for ' + path);
	return m[1];
}

function copy_file(src, dst, mode) {
	let st = fs.lstat(src);
	if (st?.type != 'file' || st.size <= 0 || st.size > max_image_bytes)
		die('Expected a bounded regular firmware image.');
	let r = fs.open(src, 'r');
	if (!r)
		die('Could not open firmware image.');
	let w = fs.open(dst, 'w', mode ?? 0600);
	if (!w) {
		r.close();
		die('Could not stage image in RAM.');
	}
	let total = 0;
	while (true) {
		let chunk = r.read(65536);
		if (chunk == null) {
			r.close();
			w.close();
			die('Read failure while staging image.');
		}
		if (length(chunk) == 0)
			break;
		if (w.write(chunk) != length(chunk)) {
			r.close();
			w.close();
			die('Write failure while staging image.');
		}
		total += length(chunk);
	}
	r.close();
	w.close();
	if (total != st.size)
		die('Staged image length changed while reading.');
	return total;
}

function parse_octal(field) {
	let s = '';
	for (let i = 0; i < length(field); i++) {
		let ch = substr(field, i, 1);
		if (ch == '\x00' || ch == ' ')
			break;
		if (ord(ch) < 48 || ord(ch) > 55)
			die('Invalid USTAR octal field.');
		s += ch;
	}
	if (length(s) == 0)
		return 0;
	let val = 0;
	for (let i = 0; i < length(s); i++)
		val = val * 8 + (ord(substr(s, i, 1)) - 48);
	return val;
}

function verify_ustar_checksum(hdr) {
	let expected = parse_octal(substr(hdr, 148, 8));
	let sum = 0;
	for (let i = 0; i < 512; i++) {
		if (i >= 148 && i < 156)
			sum += 32;
		else
			sum += ord(substr(hdr, i, 1));
	}
	if (sum != expected)
		die('Invalid USTAR header checksum.');
}

function read_exact(stream, size) {
	let buf = '';
	while (length(buf) < size) {
		let chunk = stream.read(size - length(buf));
		if (chunk == null || length(chunk) == 0)
			die('Unexpected EOF in USTAR archive.');
		buf += chunk;
	}
	return buf;
}

function extract_verified_ustar_kernel(tar_path, kernel_dst, expected_kernel_sha256) {
	let st = fs.lstat(tar_path);
	if (!st || st.size < 2048 || (st.size % 512) != 0)
		die('Expected a bounded uncompressed sysupgrade tar.');
	let stream = fs.open(tar_path, 'r');
	if (!stream)
		die('Could not open stripped sysupgrade tar.');

	let offset = 0;
	let seen_dir = false;
	let seen_ctrl = false;
	let seen_kernel = false;
	try {
		while (offset + 512 <= st.size) {
			let hdr = read_exact(stream, 512);
			offset += 512;
			let all_zero = true;
			for (let i = 0; i < 512; i++) {
				if (ord(substr(hdr, i, 1)) != 0) {
					all_zero = false;
					break;
				}
			}
			if (all_zero) {
				let rem = st.size - offset;
				if (rem < 512)
					die('Truncated USTAR end-of-archive padding.');
				while (offset < st.size) {
					let take = (st.size - offset > 65536) ? 65536 : (st.size - offset);
					let pad = read_exact(stream, take);
					for (let i = 0; i < length(pad); i++) {
						if (ord(substr(pad, i, 1)) != 0)
							die('Unexpected non-zero USTAR trailer bytes.');
					}
					offset += take;
				}
				break;
			}

			verify_ustar_checksum(hdr);
			if (substr(hdr, 257, 5) != 'ustar')
				die('Expected USTAR format archive.');
			let raw_name = split(substr(hdr, 0, 100), '\x00')[0];
			let prefix = split(substr(hdr, 345, 155), '\x00')[0];
			let name = length(prefix) > 0 ? (prefix + '/' + raw_name) : raw_name;
			let typeflag = substr(hdr, 156, 1);
			let size = parse_octal(substr(hdr, 124, 12));
			let clean = replace(name, /\/+$/, '');

			if (clean == tar_dir && !seen_dir) {
				if (typeflag != '5' || size != 0)
					die('Invalid sysupgrade board directory entry.');
				seen_dir = true;
			} else if (name == tar_dir + '/CONTROL' && !seen_ctrl) {
				if (!(typeflag in ['0', '\x00']) || size != length(tar_control))
					die('Invalid sysupgrade CONTROL entry.');
				let ctrl = read_exact(stream, size);
				offset += size;
				if (ctrl != tar_control)
					die('Unsupported board in sysupgrade CONTROL.');
				seen_ctrl = true;
			} else if (name == tar_dir + '/kernel' && !seen_kernel) {
				if (!(typeflag in ['0', '\x00']) || size < 64 || size > max_kernel_bytes)
					die('Invalid sysupgrade kernel entry size.');
				let w = fs.open(kernel_dst, 'w', 0600);
				if (!w)
					die('Cannot open kernel extraction target.');
				let left = size;
				while (left > 0) {
					let take = left > 65536 ? 65536 : left;
					let chunk = read_exact(stream, take);
					if (w.write(chunk) != take) {
						w.close();
						die('Write failure extracting kernel.');
					}
					offset += take;
					left -= take;
				}
				w.close();
				seen_kernel = true;
			} else {
				die('Unexpected or duplicate entry in sysupgrade tar: ' + name);
			}

			let pad_len = (512 - (size % 512)) % 512;
			if (pad_len > 0) {
				read_exact(stream, pad_len);
				offset += pad_len;
			}
		}
	} catch (err) {
		stream.close();
		die(err.message ?? 'Invalid sysupgrade tar archive.');
	}
	stream.close();
	if (!seen_dir || !seen_ctrl || !seen_kernel)
		die('Incomplete sysupgrade tar archive.');
	if (file_sha256(kernel_dst) != expected_kernel_sha256)
		die('Extracted kernel differs from signed metadata SHA-256.');
}

function parse_and_validate_metadata(metadata_path) {
	let encoded = fs.readfile(metadata_path, 4097);
	if (!encoded || length(encoded) > 4096)
		die('OpenWrt image metadata has an invalid size.');
	let info = json(encoded);
	if (info?.metadata_version != '1.1' || info.compat_version != '1.0' ||
	    type(info.supported_devices) != 'array' || length(info.supported_devices) != 1 ||
	    info.supported_devices[0] != board ||
	    !(info.z500_kernel?.variant in ['v11', 'v11-ubi-quiesce', 'v11-universal']) ||
	    type(info.z500_kernel?.sha256) != 'string' || !match(info.z500_kernel.sha256, digest_pattern))
		die('The image metadata does not match the Z500 upgrade profile.');
	return info.z500_kernel;
}

function verify_signed_bundle(src_path, directory, extract_dst) {
	let pub_st = fs.lstat(pubkey_path);
	if (pub_st?.type != 'file' || pub_st.size <= 0 || pub_st.size > 4096)
		die('Sysupgrade public key is missing or unsafe.');

	let staged = directory + '/image.bin';
	let sig_path = directory + '/image.sig';
	let metadata_path = directory + '/metadata.json';
	let kernel_path = directory + '/kernel.uImage';
	let total_len = copy_file(src_path, staged, 0600);
	let overall_digest = file_sha256(staged);

	if (system([fwtool_bin, '-q', '-s', sig_path, '-t', staged]))
		die('Could not extract OpenWrt image signature.');
	let sig_st = fs.lstat(sig_path);
	let after_sig_st = fs.lstat(staged);
	if (sig_st?.type != 'file' || sig_st.size <= 0 || sig_st.size > 512 ||
	    !after_sig_st || (total_len - after_sig_st.size) != sig_st.size + 16)
		die('Unexpected OpenWrt signature trailer layout.');

	if (system([usign_bin, '-V', '-q', '-m', staged, '-p', pubkey_path, '-x', sig_path]))
		die('Ed25519 signature verification failed.');

	if (system([fwtool_bin, '-q', '-i', metadata_path, '-t', staged]))
		die('Could not read OpenWrt image metadata.');
	let meta_st = fs.lstat(metadata_path);
	let after_meta_st = fs.lstat(staged);
	if (meta_st?.type != 'file' || meta_st.size <= 0 || meta_st.size > 4096 ||
	    !after_meta_st || (after_sig_st.size - after_meta_st.size) != meta_st.size + 24)
		die('Unexpected OpenWrt metadata trailer layout.');

	let info = parse_and_validate_metadata(metadata_path);
	extract_verified_ustar_kernel(staged, kernel_path, info.sha256);
	if (extract_dst != null) {
		copy_file(kernel_path, extract_dst, 0600);
		if (file_sha256(extract_dst) != info.sha256)
			die('Extracted kernel destination checksum mismatch.');
	}
	return { board, auth: 'usign', image_sha256: overall_digest, kernel: info };
}

function verify_pinned_bundle(src_path, expected_digest, directory) {
	let staged = directory + '/image.bin';
	let metadata_path = directory + '/metadata.json';
	copy_file(src_path, staged, 0600);
	if (file_sha256(staged) != expected_digest)
		die('The image differs from the build receipt.');
	if (system([fwtool_bin, '-q', '-i', metadata_path, staged]))
		die('Could not read OpenWrt image metadata.');
	let info = parse_and_validate_metadata(metadata_path);
	return { board, auth: 'sha256', image_sha256: expected_digest, kernel: info };
}

let mode = null;
let image_path = null;
let pinned_digest = null;
let extract_dst = null;

if (length(ARGV) == 1) {
	mode = 'usign';
	image_path = ARGV[0];
} else if (length(ARGV) == 2 && match(ARGV[1], digest_pattern)) {
	mode = 'sha256';
	image_path = ARGV[0];
	pinned_digest = ARGV[1];
} else if (length(ARGV) == 3 && ARGV[1] == '--extract-kernel' && length(ARGV[2]) > 0) {
	mode = 'usign';
	image_path = ARGV[0];
	extract_dst = ARGV[2];
} else {
	warn('Usage: z500-upgrade-check IMAGE [BUILD_RECEIPT_SHA256 | --extract-kernel DST]\n');
	exit(2);
}

let compatible = fs.readfile(compatible_path, 256);
if (split(compatible ?? '', '\x00')[0] != board) {
	warn('The running device is outside the Z500 upgrade profile.\n');
	exit(1);
}

let source = fs.lstat(image_path);
if (source?.type != 'file' || source.size <= 0 || source.size > max_image_bytes) {
	warn('Expected a bounded regular firmware image.\n');
	exit(1);
}

let directory = fs.mkdtemp('/tmp/z500-upgrade-XXXXXX');
if (!directory) {
	warn('Could not allocate a private staging directory.\n');
	exit(1);
}

let report, error;
try {
	if (mode == 'usign')
		report = verify_signed_bundle(image_path, directory, extract_dst);
	else
		report = verify_pinned_bundle(image_path, pinned_digest, directory);
} catch (failure) {
	error = failure.message;
}

for (let name in ['kernel.uImage', 'metadata.json', 'image.sig', 'image.bin'])
	fs.unlink(directory + '/' + name);
if (!fs.rmdir(directory) || !report) {
	warn((error ?? 'Could not clean the image check staging directory.') + '\n');
	exit(1);
}
printf('%J\n', report);
