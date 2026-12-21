#!/bin/sh
set -eu
mkdir -p build/tools
curl -fL --retry 3 https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-x86_64.AppImage -o build/tools/linuxdeploy
printf '%s\n' 'c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d  build/tools/linuxdeploy' | sha256sum -c -
chmod +x build/tools/linuxdeploy
