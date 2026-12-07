#!/bin/sh
# SPDX-License-Identifier: MIT

valid=false
if [ "$#" -eq 1 ]; then
    if [ -f /etc/z500/sysupgrade.pub ] && [ ! -L /etc/z500/sysupgrade.pub ]; then
        if /usr/sbin/z500-upgrade-check "$1" >/dev/null 2>&1; then
            valid=true
        fi
    elif IFS= read -r digest < /etc/z500/trusted-sysupgrade.sha256 && [ "${#digest}" -eq 64 ]; then
        case "$digest" in
            *[!0-9a-f]*) ;;
            *)
                if /usr/sbin/z500-upgrade-check "$1" "$digest" >/dev/null 2>&1; then
                    valid=true
                fi
                ;;
        esac
    fi
fi

printf '{"valid":%s,"forceable":false,"allow_backup":false}\n' "$valid"
