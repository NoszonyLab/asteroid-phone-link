#!/bin/sh
# run.sh ASTEROID-SETTINGS QML-ASTEROID [PICTURES ICONS]
# Tests the page of the patch in layer/ with the settings app and the controls of
# the two checkouts, on screens of different shapes and in both languages. With a
# directory for them, also pictures. Needs qmltestrunner, lrelease and patch.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
settings=$(cd "$1" && pwd)
controls=$(cd "$2" && pwd)/src/controls/qml
pictures=${3:+$(cd "$3" && pwd)}
icons=${4:+$(cd "$4" && pwd)}
runner=$(command -v qmltestrunner-qt6 || command -v qmltestrunner || ls /usr/lib/qt6/bin/qmltestrunner)
lrelease=$(command -v lrelease-qt6 || command -v lrelease || ls /usr/lib/qt6/bin/lrelease)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

mkdir "$tmp/settings" "$tmp/test"
cp -r "$settings/src" "$settings/i18n" "$tmp/settings"
for p in "$here"/../../layer/recipes-asteroid/asteroid-settings/files/*.patch; do
    patch -s -p1 -d "$tmp/settings" < "$p"
done
qml=$tmp/settings/src/qml
cp "$here"/tst_internet.qml "$qml"/InternetPage.qml "$qml"/main.qml "$tmp/test"
# the other pages, and what only they and main.qml need
for p in "$qml"/*Page.qml; do
    [ -e "$tmp/test/${p##*/}" ] || echo 'import QtQuick; Item { }' > "$tmp/test/${p##*/}"
done
cp -r "$here/imports" "$tmp/imports"
for c in $(sed -n 's/.* \(.*\.qml\)$/\1/p' "$here/imports/org/asteroid/controls/qmldir"); do
    [ -e "$tmp/imports/org/asteroid/controls/$c" ] || cp "$controls/$c" "$tmp/imports/org/asteroid/controls"
done
mkdir -p "$tmp/imports/Nemo/Configuration" "$tmp/imports/Arguments"
printf 'module Arguments\nsingleton Arguments 1.0 Arguments.qml\n' > "$tmp/imports/Arguments/qmldir"
printf 'module Nemo.Configuration\nConfigurationValue 1.0 ConfigurationValue.qml\n' > "$tmp/imports/Nemo/Configuration/qmldir"
echo 'import QtQuick; QtObject { property string key; property var defaultValue; property var value: defaultValue }' \
    > "$tmp/imports/Nemo/Configuration/ConfigurationValue.qml"
# what the page compares is what phone-linkd says
for s in $(sed -n 's/.*case "\(.*\)":/\1/p' "$qml/InternetPage.qml" | tr ' ' '~'); do
    s=$(echo "$s" | tr '~' ' ')
    grep -qF "\"$s\"" "$here"/../../watch/src/fast.c || { echo "phone-linkd does not say: $s"; exit 1; }
done
export LC_ALL=C.UTF-8 QT_FORCE_STDERR_LOGGING=1 QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
# width, height, shape, what a round screen lacks at the bottom
for screen in 450,450,round,0 320,290,round,30 320,320,square,0 368,448,square,0; do
    for lang in en_GB pl; do
        echo "$screen $lang"
        "$lrelease" -silent -idbased "$tmp/settings/i18n/asteroid-settings.$lang.ts" -qm "$tmp/$lang.qm"
        echo "pragma Singleton
            import QtQml
            QtObject { property string screen: '$screen'; property string lang: '$lang'
                       property string pictures: '$pictures'; property string icons: '$icons' }" > "$tmp/imports/Arguments/Arguments.qml"
        timeout 120 "$runner" -silent -import "$tmp/imports" -translation "$tmp/$lang.qm" -input "$tmp/test/tst_internet.qml"
    done
done
