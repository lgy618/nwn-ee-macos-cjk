#!/bin/bash
# 从 pristine 备份重建打了中文补丁的 nwmain（arm64-only + 自动加载 nwn_cht.dylib）
# 用法: rebuild_nwmain.sh [nwmain.app 路径]
# 原始备份: ~/Documents/Neverwinter Nights/nwn_cht-src/nwmain.pristine.bak
# 备份来源: 游戏目录 bin/macos/nwmain.app/Contents/MacOS/nwmain（Universal x86_64+arm64）
set -euo pipefail

SRC="$HOME/Documents/Neverwinter Nights/nwn_cht-src"
PRISTINE="$SRC/nwmain.pristine.bak"
DYLIB_PATH="$HOME/Documents/Neverwinter Nights/override/nwn_cht.dylib"
BUNDLE="${1:-$HOME/Library/Application Support/Steam/steamapps/common/Neverwinter Nights/bin/macos/nwmain.app}"
BIN="$BUNDLE/Contents/MacOS/nwmain"
TMP="$SRC/.rebuild.$$"

# 如果给了新 bundle 但还没有备份，先从 bundle 里拷一份（仅在原版未打补丁时）
if [ ! -f "$PRISTINE" ]; then
  echo "缺少 pristine 备份: $PRISTINE"
  echo "若是原版未补丁的 nwmain（或 Steam 验证完整性后恢复的文件），请先："
  echo "  cp \"$BIN\" \"$PRISTINE\""
  exit 1
fi

mkdir -p "$(dirname "$TMP")"
cp "$PRISTINE" "$TMP"
trap 'rm -f "$TMP"' EXIT

echo "== 1/4 打 7 处分发桩 =="
python3 "$SRC/patch_nwmain.py" patch "$TMP" >/dev/null

echo "== 2/4 注入 LC_LOAD_WEAK_DYLIB =="
python3 "$SRC/add_dylib_lc.py" "$TMP" "$DYLIB_PATH" | tail -1

echo "== 3/4 削成 arm64-only（阻止 Steam 走 Rosetta x86_64 切片）=="
lipo -thin arm64 "$TMP" -output "$TMP.arm64"
mv "$TMP.arm64" "$TMP"
lipo -archs "$TMP"

echo "== 4/4 安装并重签整个 bundle =="
# 清掉 bundle 里可能残留的备份文件（会被计入密封资源）
rm -f "$BUNDLE/Contents/MacOS/nwmain.bak"
cp "$TMP" "$BIN"
codesign -s - --force --entitlements "$SRC/game.entitlements" "$BUNDLE"
codesign --verify --deep --strict --verbose=2 "$BUNDLE" 2>&1 | tail -2

echo "== 完成 =="
otool -L "$BIN" | grep -i nwn_cht || true
file "$BIN" | sed 's/.*: //'
