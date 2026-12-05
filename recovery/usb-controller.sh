#!/system/bin/sh
# SPDX-License-Identifier: Apache-2.0

# The MUSB platform instance number depends on driver probe order.
for attempt in 1 2 3 4 5 6 7 8 9 10; do
    for controller in /sys/class/udc/musb-hdrc*; do
        [ -d "$controller" ] || continue
        setprop sys.usb.controller "${controller##*/}" || exit 1
        exec setprop sys.usb.config adb
    done
    sleep 1
done

echo 'Z1 TWRP: MUSB device controller did not register' >&2
exit 1
