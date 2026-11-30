pragma Singleton
import QtQuick

// What phone-linkd has, whether it is there, and what it was asked for
QtObject {
    property bool there: true
    property bool refuses: false
    property var log: []
    property var values: ({})

    function set(name, value) {
        let v = Object.assign({}, values)
        v[name] = value
        values = v
    }
}
