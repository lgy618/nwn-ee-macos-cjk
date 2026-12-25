#!/bin/bash
# 无冬之夜：增强版 中文版启动器（macOS 原生 + 二进制钩子汉化）
# 双击运行；需先按 README 完成 dylib 安装与二进制补丁/重签名。
GAME="$HOME/Library/Application Support/Steam/steamapps/common/Neverwinter Nights"
DYLIB="$HOME/Documents/Neverwinter Nights/override/nwn_cht.dylib"

[ -x "$DYLIB" ] || { echo "缺少 dylib：$DYLIB（见 README 安装步骤）"; read -r; exit 1; }
[ -f "$GAME/bin/macos/nwmain.app/Contents/MacOS/nwmain" ] || { echo "找不到游戏：$GAME"; read -r; exit 1; }

pkill -9 -f "nwmain" 2>/dev/null
sleep 0.3
export DYLD_INSERT_LIBRARIES="$DYLIB"
cd "$GAME" || exit 1
exec "$GAME/bin/macos/nwmain.app/Contents/MacOS/nwmain" "$@"
