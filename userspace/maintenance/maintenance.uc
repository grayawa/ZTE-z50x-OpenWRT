'use strict';
import * as fs from 'fs';

const state_path = '/sys/bus/spi/devices/spi0.0/package_state';
const data_state_path = '/sys/bus/spi/devices/spi0.0/data_state';
const boot_path = '/proc/sys/kernel/random/boot_id';
const mount_path = '/proc/1/mountinfo';
const media = '/sys/class/mtd/mtd2/';
const data_media = '/sys/class/mtd/mtd3/';
const ubi_mtd_num = '/sys/class/ubi/ubi1/mtd_num';
const volume_mode = '/sys/class/ubi/ubi1/ro_mode';
const reboot_node = '/sys/bus/platform/devices/reboot/';
const reboot_once = '/tmp/z500-maintenance-reboot.requested';
const seal_hook = '/etc/rc.d/K99z5package';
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
            split(f[separator+3] ?? '', ',')[0] != expected)
            continue;
        if (f[4] == '/' && f[separator+1] == 'overlay' &&
            index(split(f[separator+3], ','), 'upperdir=/.z5-boot/package/rootfs_data/upper') >= 0)
            root++;
        if (f[4] == '/.z5-packages' && f[separator+1] == 'ubifs' && f[separator+2] == pkg_source)
            upper++;
    }
    return root == 1 && upper == 1;
}

function is_data_mode() {
    return read_word(ubi_mtd_num) == '3';
}

function inspect_data() {
    let state;
    try {
        state = json(fs.readfile(data_state_path) ?? '{}');
    }
    catch (err) {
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
    const volume = read_word(volume_mode);
    const compatible_volume = writable ? volume == '0' : (volume == '0' || volume == '1');
    if ((!writable && !sealed) || read_word(data_media+'name') != 'z500-data' ||
        read_word(data_media+'size') != '62914560' ||
        read_word(data_media+'flags') != (writable ? '0x400' : '0x0') ||
        !compatible_volume || !mounted(writable, 'ubi1:z500-data'))
        stop('The physical data mount and controller state disagree.');

    let st = fs.statvfs('/.z5-packages');
    return {
        mode: 'z500-data',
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

function inspect() {
    if (is_data_mode())
        return inspect_data();

    let state;
    try {
        state = json(fs.readfile(state_path) ?? '{}');
    }
    catch (err) {
        stop('Could not parse the package journal state.');
    }
    if (type(state) != 'object' || type(state.generation) != 'int' || state.generation < 1 ||
        state.opened !== 1 || state.journal_open !== 1 || state.users !== 1 ||
        state.error !== 0 || state.cleanup_error !== 0 ||
        type(state.erases) != 'int' || type(state.programs) != 'int' ||
        state.erases < 0 || state.programs < 0 ||
        state.erase_attempts !== state.erases || state.program_attempts !== state.programs)
        stop('Package journal is inconsistent or requires recovery.');

    const writable = state.active === 1 && state.closed === 0 && state.journal_sealed === 0;
    const sealed = state.active === 0 && state.closed === 1 && state.journal_sealed === 1;
    const volume = read_word(volume_mode);
    // Remounting UBIFS read-only can leave the attached UBI device in RW mode.
    const compatible_volume = writable ? volume == '0' : (volume == '0' || volume == '1');
    if ((!writable && !sealed) || read_word(media+'name') != 'z500-package-runtime' ||
        read_word(media+'size') != '8388608' || read_word(media+'flags') != (writable ? '0x400' : '0x0') ||
        !compatible_volume || !mounted(writable, 'ubi1:z500-packages'))
        stop('The physical package mount and journal disagree.');

    return {generation:state.generation,state:writable ? 'writable' : 'sealed',
            erases:state.erases,programs:state.programs};
}

if (length(ARGV) != 1 || index(['status','seal','reboot'],action) < 0)
    stop('Use z500-maintenance status, seal, or reboot.');

const data_mode = is_data_mode();
const boot = boot_id();
const previous = inspect();
if (action == 'status') {
    print(previous, '\n');
    exit(0);
}
if (action == 'reboot' && (fs.stat(reboot_once) || !fs.readlink(reboot_node+'driver') ||
    fs.readfile(reboot_node+'of_node/compatible') != 'syscon-reboot\0' || !fs.stat(ubus)))
    stop('Reboot is unavailable or has already been requested during this boot.');

if (previous.state == 'writable') {
    const hook = (data_mode && fs.access(data_quiesce, 'x')) ? data_quiesce : seal_hook;
    if (system([hook]))
        stop('The shutdown hook failed. Reboot request withheld.');
}

const current = inspect();
if (current.state != 'sealed' || (!data_mode && current.generation != previous.generation) || boot_id() != boot)
    stop('Could not verify the seal for this boot. Reboot request withheld.');

print(current, '\n');
if (action == 'reboot') {
    if (!fs.mkdir(reboot_once,0700))
        stop('Could not reserve a single reboot request.');
    if (system([ubus,'call','system','reboot']))
        stop('Reboot acknowledgement failed. Check the device state before retrying.');
}
