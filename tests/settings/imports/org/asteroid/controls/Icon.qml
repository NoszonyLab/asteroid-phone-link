import QtQuick
import Arguments

// ICONS of run.sh: a directory with the icons, only for pictures
Image {
    property string name
    property string dir: Arguments.icons
    source: dir && name ? "file://" + dir + "/" + name + ".svg" : ""
    sourceSize: Qt.size(width, height)
}
