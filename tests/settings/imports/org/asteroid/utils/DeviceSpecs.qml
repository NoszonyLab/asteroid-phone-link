pragma Singleton
import QtQuick
import Arguments

// The screen of the test: SCREEN of run.sh
QtObject {
    property var screen: Arguments.screen.split(",")
    property int width: Number(screen[0])
    property int height: Number(screen[1])
    property bool hasRoundScreen: screen[2] === "round"
    property int flatTireHeight: Number(screen[3])
    property bool hasWlan: true
    property bool hasSpeaker: true
}
