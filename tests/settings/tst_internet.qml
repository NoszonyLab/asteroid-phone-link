// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtTest
import Arguments
import Connman
import org.asteroid.settings
import org.asteroid.utils

// The internet page of the settings, with a phone-linkd that is made up
Item {
    id: root
    width: DeviceSpecs.width
    height: DeviceSpecs.height

    Rectangle { anchors.fill: parent; gradient: Gradient {
        GradientStop { position: 0; color: "#0044A6" }
        GradientStop { position: 1; color: "#00010C" }
    } }
    Loader { id: loader; anchors.fill: parent }

    TestCase {
        id: test
        name: "internet"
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
        function labels(shown) {
            return find(page, o => o.text !== undefined && o.elide !== undefined && o.text !== ""
                                   && (!shown || o.visible))
        }
        function cycler() { return find(page, o => o.valueArray !== undefined)[0] }
        function fastSwitch() { return find(page, o => o.rowMargin !== undefined && o.checked !== undefined)[0] }
        function flickable() { return find(page, o => o.flickableDirection !== undefined && o.contentHeight > 0)[0] }
        function open(source) {
            loader.source = ""
            loader.source = source
            tryVerify(() => loader.item !== null)
            // laid out
            tryVerify(() => flickable() && flickable().contentItem.children[0].children[2].y > 0)
        }
        function tap(row) { mouseClick(row, row.width / 2, row.height / 2); wait(0) }
        function status(o) { for (let k in o) Fake.set(k, o[k]) }

        function init() {
            Fake.there = true
            Fake.refuses = false
            Fake.log = []
            Bluetooth.powered = true
            Wifi.connected = false
            Fake.values = { mode: "auto", state: "idle", online: true, fast: "idle", fastMode: "auto", fastReason: "" }
            open("InternetPage.qml")
        }

        function test_state_data() {
            return [
                { tag: "off", set: { mode: "off", state: "off" }, icon: "ios-cloud-outline", text: "id-internet-off", path: "",
                  fast: "id-internet-off" },
                { tag: "no-bluetooth", bt: false, set: { state: "disconnected", fast: "" }, icon: "ios-cloud-outline", text: "id-bluetooth-off", path: "" },
                { tag: "no-phone", set: { state: "disconnected", fast: "" }, icon: "ios-cloud-outline", text: "id-internet-no-phone", path: "" },
                { tag: "phone-offline", set: { online: false }, icon: "ios-cloud-done-outline", text: "id-internet-phone-offline", path: "" },
                { tag: "idle", set: {}, icon: "ios-cloud-done-outline", text: "id-internet-idle", path: "id-internet-le" },
                { tag: "request", set: { mode: "request" }, icon: "ios-cloud-done-outline", text: "id-internet-idle", path: "id-internet-le" },
                { tag: "le", set: { state: "active" }, icon: "ios-cloud-done-outline", text: "id-internet-online", path: "id-internet-le" },
                { tag: "classic", set: { state: "active", fast: "on" }, icon: "ios-cloud-done-outline", text: "id-internet-online", path: "id-internet-classic" },
                { tag: "wifi", wifi: true, set: {}, icon: "ios-cloud-done-outline", text: "id-internet-idle", path: "id-internet-le", wifiLine: true },
                { tag: "wifi-classic", wifi: true, set: { state: "active", fast: "on" }, text: "id-internet-online", path: "id-internet-classic", wifiLine: true },
                { tag: "late-bluez", bt: false, set: {}, text: "id-internet-idle", path: "id-internet-le" },
                { tag: "wifi-no-phone", wifi: true, set: { state: "disconnected" }, icon: "ios-cloud-outline", text: "id-internet-no-phone", path: "", wifiLine: true },
                { tag: "wifi-off", wifi: true, set: { mode: "off", state: "off" }, icon: "ios-cloud-outline", text: "id-internet-off", path: "",
                  fast: "id-internet-off" },
                { tag: "pair", set: { fast: "not possible", fastReason: "no authenticated classic key, pair again" }, text: "id-internet-idle", path: "id-internet-le",
                  fast: "id-internet-fast-pair" },
                { tag: "older", set: { fast: "not possible", fastReason: "the phone's app is older" }, text: "id-internet-idle", path: "id-internet-le",
                  fast: "id-internet-fast-update" },
                { tag: "phone-off", set: { fast: "resting", fastReason: "switched off on the phone" }, text: "id-internet-idle", path: "id-internet-le",
                  fast: "id-internet-fast-phone-off" },
                { tag: "saving", set: { fast: "resting", fastReason: "the phone saves power" }, text: "id-internet-idle", path: "id-internet-le",
                  fast: "id-internet-fast-saving" },
                { tag: "fast-off", set: { fast: "off", fastMode: "off", fastReason: "switched off" }, text: "id-internet-idle", path: "id-internet-le" },
                { tag: "radio", set: { fast: "resting", fastReason: "not connected in time" }, text: "id-internet-idle", path: "id-internet-le" }
            ]
        }

        function test_state(d) {
            Bluetooth.powered = d.bt !== false
            Wifi.connected = d.wifi === true
            status(d.set)
            wait(0)
            compare(page.stateText(), qsTrId(d.text))
            compare(page.pathText(), [d.path, d.wifiLine ? "id-internet-wifi-first" : ""].filter(x => x).map(x => qsTrId(x)).join("<br>"))
            compare(page.fastText(), qsTrId(d.fast || "id-internet-fast-description"))
            if (d.icon)
                compare(find(page, o => o.name !== undefined && /cloud/.test(o.name))[0].name, d.icon)
            // always something that can be set, and it says what is set
            verify(cycler().enabled)
            compare(cycler().currentValue, page.modeLabels[page.modeValues.indexOf(Fake.values.mode)])
            compare(fastSwitch().enabled, Fake.values.mode !== "off")
            compare(fastSwitch().checked, Fake.values.fastMode === "auto")
            // everything translated, shown whole, on the screen
            for (let l of labels(true)) {
                verify(!/id-/.test(l.text), l.text)
                verify(!l.truncated, l.text)
                verify(l.contentWidth <= l.width + 1, l.text + " " + l.contentWidth + " of " + l.width)
                verify(l.contentHeight <= l.height + 1, l.text + " " + l.contentHeight + " of " + l.height)
                for (let word of l.text.replace(/<[^>]*>/g, " ").split(/\s+/))
                    verify(metricsOf(l, word) <= l.width, word + " is broken")
            }
            picture(d.tag)
            flickable().contentY = flickable().contentHeight - flickable().height
            picture(d.tag + "-end")
        }

        function metricsOf(l, word) {
            metrics.font = l.font
            metrics.text = word
            return metrics.advanceWidth
        }

        // On a round screen nothing may be where there is none
        function test_round() {
            if (!DeviceSpecs.hasRoundScreen)
                return
            let flick = flickable()
            let r = root.width / 2
            let seen = 0
            for (let l of labels(true)) {
                // where it can be brought to the middle, or as near as the page goes
                let top = Math.max(0, flick.contentHeight - flick.height)
                flick.contentY = 0
                let y = l.mapToItem(root, 0, l.height / 2).y
                flick.contentY = Math.max(0, Math.min(top, y - r))
                let p = l.mapToItem(root, 0, 0)
                let left = l.horizontalAlignment === Text.AlignHCenter ? p.x + (l.width - l.contentWidth) / 2 : p.x
                let right = left + l.contentWidth
                let lines = [p.y + (l.height - l.contentHeight) / 2, p.y + (l.height + l.contentHeight) / 2]
                for (let at of lines)
                    for (let x of [left, right])
                        verify(Math.hypot(x - r, at - r) <= r + 1, l.text + " at " + x + "," + at)
                seen++
            }
            verify(seen >= 4)
        }

        function test_mode() {
            tap(cycler())
            compare(Fake.log, ["SetMode off"])
            compare(cycler().currentValue, page.modeLabels[0])
            status({ state: "off" })
            compare(page.stateText(), qsTrId("id-internet-off"))
            tap(cycler())
            tap(cycler())
            compare(Fake.log, ["SetMode off", "SetMode request", "SetMode auto"])
        }

        function test_fast() {
            tap(fastSwitch())
            compare(Fake.log, ["SetFast off"])
            compare(fastSwitch().checked, false)
            tap(fastSwitch())
            compare(Fake.log, ["SetFast off", "SetFast auto"])
            compare(fastSwitch().checked, true)
            // somebody else's change
            status({ fastMode: "off" })
            compare(fastSwitch().checked, false)
        }

        function test_fast_while_off() {
            status({ mode: "off", state: "off" })
            tap(fastSwitch())
            compare(Fake.log, [])
        }

        function test_refused() {
            Fake.refuses = true
            tap(fastSwitch())
            tap(cycler())
            compare(Fake.log, ["SetFast off", "SetMode off"])
            compare(fastSwitch().checked, true)
            compare(cycler().currentValue, page.modeLabels[2])
            Fake.refuses = false
            tap(fastSwitch())
            compare(fastSwitch().checked, false)
        }

        // gone, and back with other settings
        function test_restart() {
            Fake.there = false
            wait(0)
            compare(page.stateText(), qsTrId("id-internet-not-running"))
            compare(page.fastText(), qsTrId("id-internet-not-running"))
            verify(!cycler().enabled && !fastSwitch().enabled)
            tap(cycler())
            tap(fastSwitch())
            compare(Fake.log, [])
            picture("not-running")
            Fake.values = { mode: "request", state: "idle", online: true, fast: "off", fastMode: "off", fastReason: "" }
            Fake.there = true
            wait(0)
            compare(cycler().currentValue, page.modeLabels[1])
            compare(fastSwitch().checked, false)
        }

        // in the list only while there is a phone-linkd, next to the WiFi
        function test_list() {
            open("main.qml")
            let items = find(page, o => o.iconName !== undefined)
            let at = items.findIndex(i => i.title === qsTrId("id-internet-page"))
            verify(at > 0)
            compare(items[at - 1].title, qsTrId("id-wifi-page"))
            verify(items[at].visible)
            let label = find(items[at], o => o.text === items[at].title && o.elide !== undefined)[0]
            verify(label.mapToItem(root, label.contentWidth, 0).x < root.width * 0.9, "the title fits")
            flickable().contentY = items[at].y - root.height / 2
            wait(0)
            picture("list")
            Fake.there = false
            wait(0)
            verify(!items[at].visible)
            picture("list-without")
            Fake.there = true
            tryVerify(() => items[at + 1].y > items[at].y)
            flickable().contentY = items[at].y - root.height / 2
            tap(items[at])
            tryVerify(() => find(page, o => o.modeValues !== undefined).length === 1)
        }

        function picture(tag) {
            let dir = Arguments.pictures
            if (!dir)
                return
            let name = dir + "/" + Arguments.lang + "-" + Arguments.screen.replace(/,/g, "-") + "-" + tag + ".png"
            wait(600)
            verify(grab(name))
        }
        function grab(name) {
            let done = false
            root.grabToImage(r => { done = r.saveToFile(name) })
            tryVerify(() => done)
            return done
        }
    }

    TextMetrics { id: metrics }
}
