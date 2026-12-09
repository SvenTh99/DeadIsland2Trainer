#!/usr/bin/env bash
# Baut und startet die automatischen Tests (Linux, z. B. WSL): sudo apt install clang
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/tests
CXX=${CXX:-clang++}
$CXX -std=c++17 -O2 -g -Wall -Wextra -pthread tests/dummy_game.cpp -o build/tests/dummy_game
$CXX -std=c++17 -O2 -g -Wall -Wextra -pthread -Isrc \
    src/scanner.cpp src/memutil.cpp src/uobject.cpp src/freezer.cpp src/trainer_core.cpp src/ue.cpp \
    tests/platform_linux.cpp tests/test_main.cpp -o build/tests/test_runner
EXE=""
[ -f DeadIsland2Trainer.exe ] && EXE=DeadIsland2Trainer.exe
build/tests/test_runner build/tests/dummy_game $EXE

# End-to-End: echte Windows-Oberflaeche mit emulierter Win32-API
# -fno-builtin: sonst ersetzt clang Zaehlschleifen ueber wchar_t durch glibc-wcslen (4-Byte-Zeichen),
# was mit -fshort-wchar (2-Byte-Zeichen wie unter Windows) Pfade halbiert.
$CXX -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter -pthread -fshort-wchar -fno-builtin -DTRAINER_WIN_EMU -Isrc \
    tests/win_emu.cpp src/main_win.cpp src/platform_win.cpp src/scanner.cpp src/memutil.cpp src/uobject.cpp \
    src/freezer.cpp src/trainer_core.cpp src/ue.cpp -o build/tests/win_emu
build/tests/win_emu build/tests/dummy_game
