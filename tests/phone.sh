#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# phone.sh ASTEROIDOSSYNC DIR: FakePhone with AsteroidOSSync's proxy, for java -cp "DIR:DIR/*".
# Needs javac, and for a proxy in Kotlin kotlinc, of kotlinc.sh, in the path.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
java=$1/app/src/main/java
proxy=$java/org/asteroidos/sync/internet
mkdir -p "$2"
# what Android is not needed for; grep -L says nothing by its result
plain() { find "$proxy" -name "$1" -exec grep -L 'import android' {} + || true; }
kotlin=$(plain '*.kt')
if [ -n "$kotlin" ]; then
    # shellcheck disable=SC2086
    kotlinc -jvm-target 17 -d "$2" $kotlin $(plain '*.java')
    cp "$(dirname "$(readlink -f "$(command -v kotlinc)")")/../lib/kotlin-stdlib.jar" "$2"
fi
javac -d "$2" -cp "$2" -sourcepath "$java" "$here/FakePhone.java"
