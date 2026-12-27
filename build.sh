#!/bin/sh
# Builds the Papyrus engine as a single static Windows x64 exe.
# Needs zig (pip install ziglang). Works on Linux/macOS (cross-compile) and on Windows under Git Bash.
set -e
PY="${PYTHON:-python3}"
VER="$(tr -d ' \r\n' < VERSION)"
mkdir -p dist
# Icon and version details (shown in Explorer, Task Manager and the tray), generated with the version number
V4="$(echo "$VER" | tr '.' ',' ),0"
cat > dist/papyrus-engine.rc <<RC
1 ICON "../assets/papyrus.ico"
2 ICON "../assets/tray-white.ico"
3 ICON "../assets/tray-dark.ico"
4 ICON "../assets/tray-gold.ico"
1 VERSIONINFO
FILEVERSION $V4
PRODUCTVERSION $V4
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "CompanyName", "Opifex Studios"
      VALUE "FileDescription", "Papyrus recorder"
      VALUE "FileVersion", "$VER"
      VALUE "InternalName", "papyrus-engine"
      VALUE "LegalCopyright", "MIT licence"
      VALUE "OriginalFilename", "papyrus-engine.exe"
      VALUE "ProductName", "Papyrus"
      VALUE "ProductVersion", "$VER"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
RC
"$PY" -m ziglang c++ -target x86_64-windows-gnu -std=c++20 -O2 -municode -static \
  -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter \
  -DPAPYRUS_VER="\"$VER\"" \
  engine/src/main.cpp dist/papyrus-engine.rc -o dist/papyrus-engine.exe \
  -ld3d11 -ldxgi -lavrt -lpdh -lpsapi -lwinmm -luser32 -lole32 -lshell32 -lgdi32 -ladvapi32 -lcomctl32 -ldwmapi -lversion -lmfplat -loleaut32 -lmmdevapi -Wl,--subsystem,windows -s
ls -l dist/papyrus-engine.exe
# "sh build.sh test" also makes the test build (engine/tests), which plays a file instead of capturing the screen
if [ "$1" = test ]; then
  "$PY" -m ziglang c++ -target x86_64-windows-gnu -std=c++20 -O2 -municode -static -DPAPYRUS_TEST_FEED -DPAPYRUS_VER="\"$VER\"" \
    -Wno-unused-function engine/src/main.cpp dist/papyrus-engine.rc -o engine/tests/papyrus-test.exe \
    -ld3d11 -ldxgi -lavrt -lpdh -lpsapi -lwinmm -luser32 -lole32 -lshell32 -lgdi32 -ladvapi32 -lcomctl32 -ldwmapi -lversion -lmfplat -loleaut32 -lmmdevapi -Wl,--subsystem,windows -s
fi
