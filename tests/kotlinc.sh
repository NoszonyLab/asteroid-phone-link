#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# kotlinc.sh DIR: the Kotlin compiler of AsteroidOSSync in DIR/kotlinc, checked. Needs curl and unzip.
set -eu
version=2.4.21
sum=7cc140e76daf416a0424a5557f99afd7ca89ebd463ea1101261e3e01c33e75cd
mkdir -p "$1"
zip=$(mktemp "$1/kotlinc.XXXXXX")
trap 'rm -f "$zip"' EXIT
curl -sSfL -o "$zip" "https://github.com/JetBrains/kotlin/releases/download/v$version/kotlin-compiler-$version.zip"
echo "$sum  $zip" | sha256sum -c --quiet
unzip -q -o "$zip" -d "$1"
