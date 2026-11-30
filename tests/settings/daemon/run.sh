#!/bin/sh
# daemon/run.sh DAEMON ASTEROID-SETTINGS QML-ASTEROID
# The page with phone-linkd, over a system bus with its policy, as the user ceres. Needs
# root, a user ceres, /dev/net/tun, dbus-daemon, setpriv, patch, and cmake and the headers of Qt.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
daemon=$(realpath "$1")
tmp=$(mktemp -d)
chmod 755 "$tmp"
trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$tmp"' EXIT

mkdir "$tmp/settings" "$tmp/test" "$tmp/state" "$tmp/out"
cp -r "$2/src" "$2/i18n" "$tmp/settings"
for p in "$here"/../../../layer/recipes-asteroid/asteroid-settings/files/*.patch; do
    patch -s -p1 -d "$tmp/settings" < "$p"
done
cmake -S "$here" -B "$tmp/build" -DSETTINGS="$tmp/settings" > "$tmp/out/build"
cmake --build "$tmp/build" >> "$tmp/out/build" 2>&1 || { cat "$tmp/out/build"; exit 1; }
cp "$here/tst_daemon.qml" "$tmp/settings/src/qml/InternetPage.qml" "$tmp/test"
cp -r "$here/../imports" "$tmp/imports"
rm -r "$tmp/imports/org/asteroid/settings"
for c in $(sed -n 's/.* \(.*\.qml\)$/\1/p' "$tmp/imports/org/asteroid/controls/qmldir"); do
    [ -e "$tmp/imports/org/asteroid/controls/$c" ] || cp "$3/src/controls/qml/$c" "$tmp/imports/org/asteroid/controls"
done
mkdir "$tmp/imports/Arguments"
printf 'module Arguments\nsingleton Arguments 1.0 Arguments.qml\n' > "$tmp/imports/Arguments/qmldir"
echo 'pragma Singleton
    import QtQml
    QtObject { property string screen: "450,450,round,0"; property string icons }' > "$tmp/imports/Arguments/Arguments.qml"

cat > "$tmp/bus.conf" << X
<busconfig><type>system</type><listen>unix:path=$tmp/bus</listen><auth>EXTERNAL</auth>
<policy context="default"><allow user="*"/><deny own="*"/><deny send_type="method_call"/><allow send_type="signal"/>
<allow send_requested_reply="true" send_type="method_return"/><allow send_requested_reply="true" send_type="error"/>
<allow receive_type="method_call"/><allow receive_type="method_return"/><allow receive_type="error"/><allow receive_type="signal"/>
<allow send_destination="org.freedesktop.DBus"/></policy>
<include>$here/../../../watch/data/org.asteroidos.PhoneLink.conf</include></busconfig>
X
dbus-daemon --config-file "$tmp/bus.conf" --nofork --nopidfile 2> "$tmp/out/bus" &
while [ ! -e "$tmp/bus" ]; do sleep 0.1; done
export DBUS_SYSTEM_BUS_ADDRESS="unix:path=$tmp/bus"
start() { "$daemon" -U "$tmp/watch" -s "$tmp/state" -w "$tmp/wake" 2> "$tmp/out/daemon" & pid=$!; }
start

export HOME="$tmp" LC_ALL=C.UTF-8 QT_FORCE_STDERR_LOGGING=1 QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
chmod -R a+rX "$tmp/build" "$tmp/imports" "$tmp/test"
setpriv --reuid ceres --regid ceres --clear-groups timeout 120 "$tmp/build/tst" -import "$tmp/imports" -input "$tmp/test" \
    > "$tmp/out/test" 2>&1 &
test=$!
while kill -0 $test 2>/dev/null && ! grep -q "stop it" "$tmp/out/test"; do sleep 0.1; done
kill $pid
wait $pid
echo "saved: $(cat "$tmp/state/mode" "$tmp/state/fast" | tr '\n' ' ')"
[ "$(cat "$tmp/state/mode" "$tmp/state/fast")" = "$(printf 'request\noff')" ] || { cat "$tmp/out/test"; exit 1; }
sleep 1
echo auto > "$tmp/state/mode"
echo auto > "$tmp/state/fast"
start
wait $test && r=0 || r=$?
cat "$tmp/out/test"
[ "$(cat "$tmp/state/mode" "$tmp/state/fast")" = "$(printf 'off\nauto')" ] || r=1
exit $r
