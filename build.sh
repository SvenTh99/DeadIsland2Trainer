#!/usr/bin/env bash
# Baut DeadIsland2Trainer.exe ohne Visual Studio / Windows SDK - nur mit clang + lld.
# Unter Linux oder WSL:  sudo apt install clang lld llvm   und dann  ./build.sh
set -euo pipefail
cd "$(dirname "$0")"

find_tool() { for t in "$@"; do command -v "$t" >/dev/null 2>&1 && { echo "$t"; return; }; done; echo "Werkzeug fehlt: $1" >&2; exit 1; }
CXX=$(find_tool clang++ clang++-18 clang++-17 clang++-16 clang++-15)
LINK=$(find_tool lld-link lld-link-18 lld-link-17 lld-link-16 lld-link-15)
DLLTOOL=$(find_tool llvm-dlltool llvm-dlltool-18 llvm-dlltool-17 llvm-dlltool-16 llvm-dlltool-15)
RC=$(find_tool llvm-rc llvm-rc-18 llvm-rc-17 llvm-rc-16 llvm-rc-15)

OUT=build/win
mkdir -p "$OUT"
for d in kernel32 user32 winmm; do "$DLLTOOL" -m i386:x86-64 -d "defs/$d.def" -l "$OUT/$d.lib"; done

FLAGS=(--target=x86_64-pc-windows-msvc -std=c++17 -O2 -ffreestanding -fno-exceptions -fno-rtti
       -fno-threadsafe-statics -fno-stack-protector -fasynchronous-unwind-tables -Wall -Wextra -Werror=global-constructors
       -Wno-unused-function)
SRC=(src/rt_win.cpp src/platform_win.cpp src/main_win.cpp src/scanner.cpp src/memutil.cpp
     src/uobject.cpp src/freezer.cpp src/trainer_core.cpp src/ue.cpp)
OBJS=()
(cd res && "$RC" /nologo /fo ../$OUT/trainer.res trainer.rc)
for f in "${SRC[@]}"; do
  o="$OUT/$(basename "${f%.cpp}").obj"
  "$CXX" "${FLAGS[@]}" -c "$f" -o "$o"
  OBJS+=("$o")
done
"$LINK" /nologo /subsystem:console /entry:trainer_entry /nodefaultlib /opt:ref /opt:icf /dynamicbase /nxcompat /manifest:no \
  /out:DeadIsland2Trainer.exe "${OBJS[@]}" "$OUT/trainer.res" "$OUT/kernel32.lib" "$OUT/user32.lib" "$OUT/winmm.lib"
echo "Fertig: $(pwd)/DeadIsland2Trainer.exe ($(stat -c %s DeadIsland2Trainer.exe) Bytes)"
