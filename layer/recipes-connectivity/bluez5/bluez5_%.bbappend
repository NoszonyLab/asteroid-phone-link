# Classic Bluetooth next to LE, for headphones and for phone-link's faster path.
# The adapter stays undiscoverable, so that the advertisements keep saying that
# there is no BR/EDR and phones pair over LE as before.
do_install:append() {
    sed -i 's/^ControllerMode *=.*/ControllerMode = dual/' ${D}${sysconfdir}/bluetooth/main.conf
    grep -qx 'ControllerMode = dual' ${D}${sysconfdir}/bluetooth/main.conf
}
