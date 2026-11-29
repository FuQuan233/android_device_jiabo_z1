#!/vendor/bin/sh
# SPDX-License-Identifier: Apache-2.0

# The MUSB platform instance number depends on probe order.
for attempt in 1 2 3 4 5 6 7 8 9 10; do
    for controller in /sys/class/udc/musb-hdrc*; do
        [ -d "$controller" ] || continue
        /vendor/bin/setprop vendor.z1.usbcontroller "${controller##*/}"
        exit $?
    done
    /vendor/bin/sleep 1
done

echo 'Z1 USB: MUSB device controller not registered' >&2
exit 1
