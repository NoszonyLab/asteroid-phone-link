import QtQuick

// As phonelink.cpp of the patch
QtObject {
    readonly property bool running: Fake.there
    readonly property string mode: running && Fake.values.mode || ""
    readonly property string state: running && Fake.values.state || ""
    readonly property bool online: running && Fake.values.online || false
    readonly property string fast: running && Fake.values.fast || ""
    readonly property string fastMode: running && Fake.values.fastMode || ""
    readonly property string fastReason: running && Fake.values.fastReason || ""

    function setMode(mode) { ask("SetMode", "mode", mode) }
    function setFastMode(mode) { ask("SetFast", "fastMode", mode) }
    function ask(method, name, value) {
        Fake.log.push(method + " " + value)
        if (!Fake.refuses)
            Fake.set(name, value)
    }
}
