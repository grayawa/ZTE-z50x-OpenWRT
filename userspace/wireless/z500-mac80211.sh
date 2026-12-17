#!/usr/bin/ucode
// SPDX-License-Identifier: GPL-2.0-only
'use strict';

import * as fs from 'fs';
import * as uci from 'uci';
import * as ubus from 'ubus';

const radios = {
	radio0: { pci: '0001:01:00.0', band: '2g', mode: 'g', ifname: 'z5ap2g', max_ap: 3 },
	radio1: { pci: '0000:01:00.0', band: '5g', mode: 'a', ifname: 'z5ap5g', max_ap: 1 },
};
const hostapd = '/usr/sbin/hostapd';
const hostapd_exe = fs.realpath(hostapd) ?? hostapd;
const iw = '/usr/sbin/iw';
const bridge = 'br-z5lan';

if (ARGV[1] == 'dump') {
	printf('%J\n', {
		name: 'mac80211',
		device: [ ['band', 3], ['country', 3], ['channel', 5], ['htmode', 3], ['noscan', 7] ],
		iface: [
			['ssid', 3], ['encryption', 3], ['hidden', 7], ['ieee80211w', 3],
			['isolate', 7], ['ieee80211r', 7], ['mobility_domain', 3], ['ft_over_ds', 7], ['nas_identifier', 3],
		],
	});
	exit(0);
}

const name = ARGV[2];
const radio = radios[name];
if (!radio || ARGV[0] != 'mac80211')
	exit(1);

const state = '/tmp/z500-wifi-' + name;
const config = state + '/hostapd.conf';
const pidfile = state + '/hostapd.pid';
const netdev = '/sys/class/net/' + radio.ifname;

function fail(message) {
	warn(`Z500 ${name}: ${message}\n`);
	exit(1);
}

function owned_pid(pid) {
	if (!match(pid, /^[1-9][0-9]{0,6}$/))
		return false;
	let proc = '/proc/' + pid;
	let args = split(fs.readfile(proc + '/cmdline') ?? '', '\0');
	let exe = fs.readlink(proc + '/exe');
	return (exe == hostapd_exe || exe == hostapd) && index(args, config) >= 0;
}

function stop() {
	if (!fs.stat(state))
		return true;
	let pid = trim(fs.readfile(pidfile) ?? '');
	if (!pid) {
		let found = filter(fs.glob('/proc/[0-9]*') ?? [], p => owned_pid(fs.basename(p)));
		if (length(found) > 1)
			return false;
		if (length(found) == 1)
			pid = fs.basename(found[0]);
	}
	if (match(pid, /^[1-9][0-9]{0,6}$/) && fs.stat('/proc/' + pid)) {
		let proc = '/proc/' + pid;
		if (!owned_pid(pid))
			return false;
		if (system(['/bin/sh', '-c', 'kill -TERM "$1"', 'sh', pid]))
			return false;
		for (let retry = 0; retry < 5 && fs.stat(proc); retry++)
			system(['/bin/sleep', '1']);
		let exe = fs.readlink(proc + '/exe');
		if (fs.stat(proc) && (exe == hostapd_exe || exe == hostapd))
			return false;
	}
	for (let extra in fs.glob('/sys/class/net/' + radio.ifname + '-*') ?? [])
		system([iw, 'dev', fs.basename(extra), 'del']);
	if (fs.stat(state + '/created') && fs.stat(netdev) &&
	    system([iw, 'dev', radio.ifname, 'del']))
		return false;
	for (let sock in fs.glob(state + '/ctrl/' + radio.ifname + '*') ?? [])
		fs.unlink(sock);
	for (let path in [pidfile, config, state + '/created'])
		fs.unlink(path);
	fs.rmdir(state + '/ctrl');
	return fs.rmdir(state);
}

if (ARGV[1] == 'teardown')
	exit(stop() ? 0 : 1);
if (ARGV[1] != 'setup' || !ARGV[3])
	fail('unknown wireless operation');

const data = json(ARGV[3]);
const device = data.config;
let interface_ids = keys(data.interfaces);
if (length(interface_ids) < 1 || length(interface_ids) > radio.max_ap)
	fail(`expected 1..${radio.max_ap} AP interfaces`);

interface_ids = sort(interface_ids, function(a, b) {
	let na = data.interfaces[a].name ?? a;
	let nb = data.interfaces[b].name ?? b;
	let pa = (na == 'z500_home2g' || na == 'z500_home5g') ? 0 : 1;
	let pb = (nb == 'z500_home2g' || nb == 'z500_home5g') ? 0 : 1;
	if (pa != pb)
		return pa - pb;
	return (na < nb) ? -1 : ((na > nb) ? 1 : 0);
});

const ch = device.channel;
const ht = device.htmode;
const cn5g_all = [36, 40, 44, 48, 149, 153, 157, 161, 165];
if (device.band != radio.band || device.country != 'CN' || type(ch) != 'int' ||
    (radio.band == '2g' ? ch < 1 || ch > 13 : index(cn5g_all, ch) < 0))
	fail('unsupported band, channel or regulatory configuration');

let ht_capab = '';
let need_noscan = false;
let is_vht = false;
let vht_oper_chwidth = 0;
let vht_seg0 = 0;

if (radio.band == '2g') {
	if (!(ht in ['HT20', 'HT40', 'HT40+', 'HT40-']))
		fail('unsupported 2.4 GHz htmode');
	ht_capab = '[SHORT-GI-20][TX-STBC][RX-STBC1][MAX-AMSDU-3839]';
	if (ht == 'HT40') {
		ht_capab += (ch <= 7 ? '[HT40+]' : '[HT40-]') + '[SHORT-GI-40]';
		need_noscan = (device.noscan !== false);
	} else if (ht == 'HT40+') {
		if (ch > 9)
			fail('channel out of range for HT40+');
		ht_capab += '[HT40+][SHORT-GI-40]';
		need_noscan = (device.noscan !== false);
	} else if (ht == 'HT40-') {
		if (ch < 5)
			fail('channel out of range for HT40-');
		ht_capab += '[HT40-][SHORT-GI-40]';
		need_noscan = (device.noscan !== false);
	}
} else {
	if (!(ht in ['VHT20', 'VHT40', 'VHT80', 'HT20', 'HT40', 'HT40+', 'HT40-']))
		fail('unsupported 5 GHz htmode');
	ht_capab = '[LDPC][SHORT-GI-20][TX-STBC][RX-STBC1][MAX-AMSDU-3839]';
	let wide = !(ht in ['VHT20', 'HT20']);
	if (wide) {
		if (ch == 165)
			fail('channel 165 only supports 20 MHz bandwidth');
		let ht40_plus = (ch in [36, 44, 149, 157]);
		let ht40_minus = (ch in [40, 48, 153, 161]);
		if (ht == 'HT40+' && !ht40_plus)
			fail('invalid primary channel for HT40+');
		if (ht == 'HT40-' && !ht40_minus)
			fail('invalid primary channel for HT40-');
		if (!ht40_plus && !ht40_minus)
			fail('unsupported 5 GHz wide channel');
		ht_capab += (ht40_plus ? '[HT40+]' : '[HT40-]') + '[SHORT-GI-40]';
	}
	if (substr(ht, 0, 3) == 'VHT') {
		is_vht = true;
		if (ht == 'VHT80') {
			vht_oper_chwidth = 1;
			vht_seg0 = (ch >= 36 && ch <= 48) ? 42 : 155;
		} else {
			vht_oper_chwidth = 0;
		}
	}
}

for (let retry = 0; retry < 20 && trim(fs.readfile('/tmp/z500-native-radio/reg-ready') ?? '') != 'CN'; retry++)
	system(['/bin/sleep', '1']);
if (trim(fs.readfile('/tmp/z500-native-radio/reg-ready') ?? '') != 'CN')
	fail('radio setup or regulatory domain unavailable');

const phy_list = filter(fs.glob('/sys/class/ieee80211/phy*') ?? [],
	path => fs.basename(fs.realpath(path + '/device') ?? '') == radio.pci);
if (length(phy_list) != 1 || !fs.stat('/sys/class/net/' + bridge + '/bridge'))
	fail('board radio or existing LAN bridge unavailable');
if (!stop() || fs.stat(netdev) || !fs.mkdir(state, 0700))
	fail('cannot acquire the AP interface');

const phy = fs.basename(phy_list[0]);
const base_mac = trim(fs.readfile(`/sys/class/ieee80211/${phy}/macaddress`) ?? '');
const mac_bytes = split(base_mac, ':');
if (length(mac_bytes) != 6)
	fail('invalid phy mac address');

function derive_bssid(idx) {
	let b0 = (hex(mac_bytes[0]) | 0x02) & 0xfe;
	let b5 = hex(mac_bytes[5]) ^ idx;
	return sprintf('%02x:%s:%s:%s:%s:%02x', b0, mac_bytes[1], mac_bytes[2], mac_bytes[3], mac_bytes[4], b5);
}

const cursor = uci.cursor('/etc/config');
const lines = [
	`interface=${radio.ifname}`,
	'driver=nl80211',
	`hw_mode=${radio.mode}`,
	`channel=${ch}`,
	'country_code=CN',
	'ieee80211d=1',
	'ieee80211n=1',
	`ht_capab=${ht_capab}`,
	'wmm_enabled=1',
];
if (need_noscan)
	push(lines, 'noscan=1');
if (is_vht) {
	push(lines, 'ieee80211ac=1');
	push(lines, 'vht_capab=[RXLDPC][SHORT-GI-80][TX-STBC-2BY1][RX-ANTENNA-PATTERN][TX-ANTENNA-PATTERN][MAX-MPDU-3895]');
	push(lines, `vht_oper_chwidth=${vht_oper_chwidth}`);
	if (vht_seg0 > 0)
		push(lines, `vht_oper_centr_freq_seg0_idx=${vht_seg0}`);
}

const attached = [];
for (let idx = 0; idx < length(interface_ids); idx++) {
	let id = interface_ids[idx];
	let iface = data.interfaces[id];
	let o = iface.config;
	let enc = o.encryption;
	if (o.mode != 'ap' || !(enc in ['psk2', 'psk2+ccmp', 'sae-mixed', 'sae']) ||
	    length(o.network) != 1 || !(o.network[0] in ['lan', 'z5lan2']) ||
	    type(o.ssid) != 'string' || length(o.ssid) < 1 || length(o.ssid) > 32)
		fail('unsupported interface configuration');

	let key = cursor.get('wireless', iface.name, 'key');
	let raw_psk = type(key) == 'string' && match(key, /^[a-fA-F0-9]{64}$/);
	let ascii_psk = type(key) == 'string' && match(key, /^[\x20-\x7e]{8,63}$/) && trim(key) == key;
	if ((enc == 'sae' || enc == 'sae-mixed') ? !ascii_psk : (!raw_psk && !ascii_psk))
		fail('invalid wireless key');

	let ifn = (idx == 0) ? radio.ifname : `${radio.ifname}-${idx}`;
	if (idx > 0) {
		push(lines, '');
		push(lines, `bss=${ifn}`);
		push(lines, `bssid=${derive_bssid(idx)}`);
	}
	push(lines, `bridge=${bridge}`);
	push(lines, `ctrl_interface=${state}/ctrl`);

	let ssid = '';
	for (let i = 0; i < length(o.ssid); i++)
		ssid += sprintf('%02x', ord(o.ssid, i));
	push(lines, `ssid2=${ssid}`);
	push(lines, `ignore_broadcast_ssid=${o.hidden ? 1 : 0}`);
	if (o.isolate)
		push(lines, 'ap_isolate=1');
	push(lines, 'auth_algs=1');
	push(lines, 'wpa=2');
	push(lines, 'rsn_pairwise=CCMP');
	push(lines, `${raw_psk ? 'wpa_psk' : 'wpa_passphrase'}=${key}`);

	let akm = [];
	if (enc == 'psk2' || enc == 'psk2+ccmp') {
		push(akm, 'WPA-PSK');
		if (o.ieee80211r)
			push(akm, 'FT-PSK');
		if (o.ieee80211w in ['0', '1', '2'])
			push(lines, `ieee80211w=${o.ieee80211w}`);
	} else if (enc == 'sae-mixed') {
		push(akm, 'WPA-PSK');
		if (o.ieee80211r)
			push(akm, 'FT-PSK');
		push(akm, 'SAE');
		if (o.ieee80211r)
			push(akm, 'FT-SAE');
		push(lines, 'ieee80211w=1');
		push(lines, 'sae_require_mfp=1');
		push(lines, 'sae_pwe=2');
		push(lines, 'sae_groups=19 20');
	} else {
		push(akm, 'SAE');
		if (o.ieee80211r)
			push(akm, 'FT-SAE');
		push(lines, 'ieee80211w=2');
		push(lines, 'sae_require_mfp=1');
		push(lines, 'sae_pwe=2');
		push(lines, 'sae_groups=19 20');
	}
	push(lines, 'wpa_key_mgmt=' + join(' ', akm));

	if (o.ieee80211r) {
		let md = o.mobility_domain ?? '4f57';
		if (type(md) != 'string' || !match(md, /^[0-9a-fA-F]{4}$/))
			fail('invalid mobility_domain');
		let nas_id = o.nas_identifier ?? ('z500-' + ifn);
		if (type(nas_id) != 'string' || length(nas_id) < 1 || length(nas_id) > 48)
			fail('invalid nas_identifier');
		push(lines, 'nas_identifier=' + nas_id);
		push(lines, 'mobility_domain=' + lc(md));
		push(lines, `ft_over_ds=${o.ft_over_ds ? 1 : 0}`);
		push(lines, 'ft_psk_generate_local=1');
		push(lines, 'reassociation_deadline=20000');
	}
	push(attached, { id, ifname: ifn });
}

if (!match(phy, /^phy[0-9]+$/) || !fs.writefile(state + '/created', '1')) {
	fs.unlink(state + '/created');
	stop();
	fail('cannot mark AP interface state');
}
if (system([iw, 'phy', phy, 'interface', 'add', radio.ifname, 'type', '__ap'])) {
	stop();
	fail('cannot create AP interface ' + radio.ifname);
}

const conn = ubus.connect();
function notify(command, body, vif) {
	const msg = { device: name, command, data: body };
	if (vif)
		msg.interface = vif;
	conn.call('network.wireless', 'notify', msg);
	return !conn.error();
}

if (!conn || !fs.writefile(config, join('\n', lines) + '\n') || !fs.chmod(config, 0600) ||
    system([hostapd, '-B', '-P', pidfile, config])) {
	stop();
	fail('hostapd could not start');
}
let pid = '';
for (let retry = 0; retry < 5; retry++) {
	pid = trim(fs.readfile(pidfile) ?? '');
	if (owned_pid(pid))
		break;
	system(['/bin/sleep', '1']);
}
if (!owned_pid(pid)) {
	stop();
	fail('hostapd pid verification failed');
}
for (let a in attached) {
	if (!notify(1, { ifname: a.ifname }, a.id)) {
		stop();
		fail('netifd could not attach ' + a.ifname);
	}
}
if (!notify(2, { pid: +pid, exe: hostapd_exe }) || !notify(0, {})) {
	stop();
	fail('netifd could not finish wireless notify');
}
