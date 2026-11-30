// SPDX-License-Identifier: GPL-2.0-or-later
import QtQuick
import QtTest

// The page with the real PhoneLink of the patch, and with phone-linkd. run.sh next to
// it restarts phone-linkd when asked for it, with other settings.
Item {
    width: 450
    height: 450

    Loader { id: loader; anchors.fill: parent; source: "InternetPage.qml" }

    TestCase {
        name: "daemon"
        when: windowShown

        property var page: loader.item

        function find(o, f, r) {
            r = r || []
            if (f(o))
                r.push(o)
            for (let c of Array.from(o.children || []))
                find(c, f, r)
            return r
        }
        function test_daemon() {
            let cycler = find(page, o => o.valueArray !== undefined)[0]
            let fast = find(page, o => o.rowMargin !== undefined && o.checked !== undefined)[0]

            tryCompare(cycler, "currentValue", page.modeLabels[2])
            tryVerify(() => fast.checked)
            compare(page.stateText(), qsTrId("id-internet-no-phone"))
            tryVerify(() => cycler.y > 0 && fast.y > 0)
            mouseClick(cycler)
            tryCompare(cycler, "currentValue", page.modeLabels[0])
            tryVerify(() => page.stateText() === qsTrId("id-internet-off"))
            mouseClick(cycler)
            tryCompare(cycler, "currentValue", page.modeLabels[1])
            mouseClick(fast)
            tryVerify(() => !fast.checked)

            console.warn("stop it")
            tryVerify(() => page.stateText() === qsTrId("id-internet-not-running"), 15000)
            verify(!cycler.enabled && !fast.enabled)
            tryCompare(cycler, "currentValue", page.modeLabels[2], 15000)
            tryVerify(() => fast.checked)

            mouseClick(fast)
            tryVerify(() => !fast.checked)
            mouseClick(fast)
            tryVerify(() => fast.checked)
            mouseClick(cycler)
            tryCompare(cycler, "currentValue", page.modeLabels[0])
        }
    }
}
