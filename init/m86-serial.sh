#!/vendor/bin/sh
#
# Copyright (C) 2026 Meizu PRO 5 Mainline Project
# SPDX-License-Identifier: Apache-2.0
#
# Dynamically read the handset serial number from Meizu PRO 5 "private"
# partition slot 0:
#   [0, 256)          = signature header
#   [256, 258)        = uint16 LE payload length (4..64)
#   [258, 258 + len)  = ASCII alphanumeric serial number
# Never hardcodes any device serial number; falls back cleanly to "m86-android".
#

PATH="/vendor/bin:/system/bin"

serial_value=""
for private_path in \
    /dev/block/platform/soc@0/15570000.ufs/by-name/private \
    /dev/block/platform/15570000.ufs/by-name/private \
    /dev/block/by-name/private \
    /dev/block/sda1; do
    if [ -r "$private_path" ]; then
        serial_len="$(od -An -tu2 -j 256 -N 2 "$private_path" 2>/dev/null | tr -d ' \t\n\r')"
        case "$serial_len" in
            ''|*[!0-9]*) serial_len=0 ;;
        esac
        if [ "$serial_len" -ge 4 ] && [ "$serial_len" -le 64 ]; then
            candidate="$(dd if="$private_path" bs=1 skip=258 count="$serial_len" 2>/dev/null)"
            case "$candidate" in
                ''|*[!A-Za-z0-9]*) candidate="" ;;
            esac
            if [ -n "$candidate" ]; then
                serial_value="$candidate"
                break
            fi
        fi
    fi
done

if [ -z "$serial_value" ]; then
    serial_value="m86-android"
fi

# Publish vendor serial property and populate ro.serialno when S-Boot omits it.
setprop ro.vendor.serialno "$serial_value" 2>/dev/null || true
existing_serial="$(getprop ro.serialno 2>/dev/null)"
if [ -z "$existing_serial" ]; then
    setprop ro.serialno "$serial_value" 2>/dev/null || true
fi

# Apply directly to ConfigFS USB gadget g1 serialnumber string if mounted.
if [ -w /config/usb_gadget/g1/strings/0x409/serialnumber ]; then
    printf '%s' "$serial_value" > /config/usb_gadget/g1/strings/0x409/serialnumber
fi

echo "m86-serial: serial=${serial_value}" > /dev/kmsg 2>/dev/null || true
exit 0
