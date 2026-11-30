pragma Singleton
import QtQuick
import org.asteroid.utils

QtObject {
    function w(number) { return number / 100 * DeviceSpecs.width }
    function h(number) { return number / 100 * (DeviceSpecs.height + DeviceSpecs.flatTireHeight) }
    function l(number) { return Math.min(w(number), h(number)) }
    property real iconButtonMargin: l(3)
    property real defaultFontSize: l(7)
}
