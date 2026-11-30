import QtQuick
QtObject {
    property string path
    readonly property bool connected: Wifi.connected
}
