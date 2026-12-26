# NWN:EE macOS 原生简体中文渲染钩子

给 **Neverwinter Nights: Enhanced Edition**（Steam，macOS，arm64，build **89.8193.37-17**）补上中文渲染：主菜单、模块选择、角色卡、物品栏、NPC 对话全部正常显示简体中文。

- 一个 `nwmain` 弱链接（`LC_LOAD_WEAK_DYLIB`）加载的 `.dylib`（也可用 `DYLD_INSERT_LIBRARIES` 注入），配合 **7 处磁盘级分发桩**（无 dylib 时自动回落原逻辑，游戏行为不变）。Steam「开始游戏」直接启动即可，无需启动器。
- 不改游戏 EXE 的逻辑，不写存档；删除 dylib + 还原 `nwmain.pristine.bak` 即完全恢复。
- 文本数据（`dialog.tlk`、字体等）**不在本仓库内**，来自第三方简体补丁包（见下文「前置条件」），本仓库只提供渲染钩子。

效果：

```
主菜单：  创建新档 / 载入游戏 / 多人游戏 / 电影回放 / 参数设置 / News / 离开
模块树：  经典战役 → 哀伤之疫 / 昂德之影 / 幽暗大军；附加内容 → 拥王者 / 暗影守卫 …
对话：    帕维尔：「你终于起来啦。我真怕你会睡一整天的觉。」 → 1. 继续
```

## 原理（两条渲染路径都要钩）

游戏带两条文本渲染路径，本钩子分别处理：

| 路径 | 钩子 | 做什么 |
|---|---|---|
| Aurora 经典 GUI | `LoadFromTTF` / `TextOut` / `CalcVis` / `UpdateCaret` | 字形图集扩到 ~6600 码点（256 Latin + CJK + 标点），UTF-8 步进解码 + 6 顶点/字形的 quad 发射 |
| Nuklear NUI | `nk_font_atlas_add` | 注入 6 组连续字形范围（Latin / 通用标点 / CJK 假名 / 全角 / CJK 统一表意文字） |
| 编码边界 | `Encoding::ToUTF8` / `FromUTF8` | 引擎在这两个方向按 cp1252 转码（中文变等长 `?`）；对合法 UTF-8 直通 |

关键坑（都踩过，写在这里省得你再踩）：

1. **`AurGetTTFTexture` 返回的位图是 4 字节/像素**（`malloc_size == w*h*4`）。按 1B/px 拷贝会把每个字形撕成横条纹——表现像乱码，实际是像素撕裂。
2. 加固运行时（hardened runtime）禁止运行期改代码 → 补丁必须**写磁盘 + `codesign -s -` 重签**（保留 `allow-dyld-environment-variables` 等 entitlements）。
3. 分发桩：`ADRP/ADD/LDR slot + CBNZ + B trampoline / BR hook`，slot 放 `__DATA` bss 尾部（离 `__LINKEDIT` 留 ≥0x50 字节），trampoline 放 `__TEXT` 段尾零填充区。**slot=0 时走原逻辑**，所以没有 dylib 时游戏完好。
4. `codesign` 会移动 FAT 内 arm64 slice 偏移——打补丁前重新解析 FAT header。
5. 字体 override 只从 **userdir** `~/Documents/Neverwinter Nights/override/` 解析，游戏目录 `ovr/` 无效；字体必须是静态 `glyf` TTF（stb_truetype 不认 CFF/OTC）。
6. 注入 dylib 后 image 0 不再是主程序——slide 必须按镜像名找 `/nwmain`。
7. `TextOutDoubleByte`（fontinfo+0x40 分支）是 16 字节空桩，跳过去整段文字一个像素都不画——本实现直接替换整个 `TextOut`，天然绕开。

## 前置条件

1. Steam 版 NWN:EE，**build 89.8193.37-17**（窗口标题可见；其他版本补丁点字节不符会拒绝打补丁）。
2. 简体文本数据包（**不含在本仓库**，遵守其作者条款）：
   - [aoyegudu/NWN-EE-CN](https://github.com/aoyegudu/NWN-EE-CN) → Releases → `NWN-EE-CN-v163-full.zip`（约 36 MB）。
   - 把包内 `lang/en/data/dialog.tlk`、`data/ovr.bif`、`data/{nwm,mod}/repository.json`、`ovr/*.ttf`、`lang/en/data/fnt_maintext.ttf` 解压合并到游戏根目录；
   - 再把 `ovr/` 下四份字体（`fnt_default.ttf`、`fnt_default_hr.ttf`、`fnt_maintext.ttf`、`jbmonoreg.ttf`）复制到 `~/Documents/Neverwinter Nights/override/`（macOS 上 game `ovr/` 不生效）。
   - `data/nwm|mod/repository.json` 的模块名依赖本钩子的 `FromUTF8` 直通，否则显示 `?`。
3. Xcode 命令行工具（clang++）——只构建 dylib 用；游戏二进制补丁用 `python3`。

## 构建与安装

```sh
make                      # 构建 nwn_cht.dylib（也可直接用仓库里预编译的 nwn_cht.dylib）

GAME="$HOME/Library/Application Support/Steam/steamapps/common/Neverwinter Nights"
BIN="$GAME/bin/macos/nwmain.app/Contents/MacOS/nwmain"

# 1) 放 dylib（先放，第 2 步的弱链接指向它）
mkdir -p "$HOME/Documents/Neverwinter Nights/override"
cp nwn_cht.dylib "$HOME/Documents/Neverwinter Nights/override/nwn_cht.dylib"

# 2) 备份原版并重建二进制：7 个分发桩 + 弱链接 dylib + 纯 arm64 切片 + 重签
cp -n "$BIN" "$HOME/Documents/Neverwinter Nights/nwn_cht-src/nwmain.pristine.bak"
bash tools/rebuild_nwmain.sh
```

`rebuild_nwmain.sh` 依次做四件事（也可手动执行，见脚本内命令）：

1. `patch_nwmain.py patch` —— 7 处磁盘级分发桩；
2. `add_dylib_lc.py` —— 往 arm64 切片插入 `LC_LOAD_WEAK_DYLIB` 指向 `override/nwn_cht.dylib`，之后**不需要** `DYLD_INSERT_LIBRARIES`；
3. `lipo -thin arm64` —— 去掉 x86_64 切片，因为 Steam 启动通用二进制时会选 x86_64 走 Rosetta（vmmap 显示 `X86-64 (translated)`），补丁/钩子全落空；
4. 对整个 `.app` 重签（`codesign -s - --force --entitlements tools/game.entitlements "$GAME/bin/macos/nwmain.app"`），`codesign --verify --deep --strict` 必须通过。
   原版 `nwmain.bak` 不要留在 bundle 里（会被算作密封资源，校验失败）。

**Steam 的「开始游戏」和 `launch-macos.command` 两种启动方式都可以**（都已实测中文正常）。启动器保留为不依赖 Steam 的备用入口：

```sh
chmod +x launch-macos.command && cp launch-macos.command ~/Applications/无冬之夜中文版.command
```

（可选）跳过片头：把 `data/mov/` 下 `beamdog.wbm`、`biowarelogo.wbm`、`wotclogo.wbm`、`nwnintro.wbm` 替换成 0.3 秒黑屏 webm（VP8+Opus），启动直达菜单。注意不要直接改名/删除——引擎会弹「无法打开影片」错误框。

## 卸载 / 回滚

| 想还原什么 | 操作 |
|---|---|
| 游戏二进制 | `cp "$HOME/Documents/Neverwinter Nights/nwn_cht-src/nwmain.pristine.bak" "$BIN"`，然后 `codesign -s - --force --entitlements tools/game.entitlements "$GAME/bin/macos/nwmain.app"` |
| 完全停用汉化 | 删掉 override 里的 dylib 即可（弱链接缺失不报错，slot=0 走原逻辑）。注意：`nwmain` 已削成 arm64-only，Steam 仍可正常启动 |
| 游戏文件 | Steam → 属性 → 已安装文件 → 验证完整性（会还原原版通用二进制并破坏补丁） |

## 自带模组（付费 DLC）汉化

原版 v163 数据包只覆盖三个经典战役（哀伤之疫 / 昂德之影 / 幽暗大军），
8 个自带模组（拥王者、暗影守卫、女巫之殇、冠军竞技赛、黑暗游侠的宝藏、
埃雷莫之风、继嗣为人、无冬象棋）仍是英文。这里附带一条把它们也变成简体中文的流水线。

**译文来源**：[改造研（kaizouken）](https://kaizouken.com/games/neverwinter-nights-ee/)
的 8193.37-17 繁中 MOD（MEGA 下载 `8193.37-17.7z`，20.2 MB）。它虽然是 Windows
`version.dll` 补丁，但数据是纯 TSV 翻译表（`bin/win32/nwn_cjk/{text,var,ui}.tsv`，
7.4 万条英→繁），覆盖全部付费 DLC 与附赠模组——这是目前唯一找到的、覆盖付费模组的译文源。
用 OpenCC `t2s` 转简体后，对自带模组的**玩家可见文本覆盖率 100%**（26,650/26,650 条）。

**结构要点**（踩过的坑）：8 个 `.mod` 里只有脚本 + `GIT` + `IFO`，真正的
DLG/UTI/UTC/ARE/UTP 文本全在 `data/hk/{km,sg,ww}_resources.hak` 里——两边都要改。

```sh
pip install opencc-python-reimplemented
cd tools/premium

# 1) 从改造研的 nwn_cjk 目录建英→简表（约 7.4 万条）
python3 build_map.py /path/to/nwn_cjk  /tmp/premium_map.json

# 2) 备份原件到 <游戏>/backup_premium_zh/ 并翻译 8 个 .mod + 3 个 .hak
python3 translate_premium.py /tmp/premium_map.json "$GAME"

# 还原
python3 translate_premium.py --restore "$GAME"
```

`translate_premium.py` 会先备份、再从备份（pristine）翻译并装回，每个文件都校验
ERF key 列表与原版一致、GFF 全部可解析。`apply_premium.py` 只改写玩家可见字段
（`Text` / `LocalizedName` / `LocName` / `FirstName` / `LastName` / `DescIdentified` /
`Description` / `MapNote` / `Mod_Name` / `Mod_Description` / `Name`），跳过开发者注释
`Comment` 与脚本变量 `Quest`。

已实测：拥王者开场对话（卡利巴斯特）、暗影守卫加载与聊天栏均为中文。
未覆盖：模组内置英文语音（无字幕配音）、个别开发者调试文本。

## 已知限制

- 只支持 build 89.8193.37-17（arm64）；游戏更新后补丁点校验不符会跳过，需重新逆向。
- 仅 BMP 内码点；四字节 UTF-8 退化为空格。
- ESC 系统菜单（选项/音频/视频）部分仍为英文——引擎 Nuklear 内联文本，v163 数据包同样未覆盖。
- 游戏内 `~` 调试控制台不可见（盲打命令仍有效）。
- 第三方模块自带的内嵌文本不受数据包管理。
- 个别字符若显示 `?`：看日志 `missing glyph U+XXXX`，把码点加进 `tools/cjk_cps.h` 与 `nk` 范围表后重建。

## 调试

```sh
export NWN_CHT_LOG=/tmp/nwn.log      # 钩子日志路径（默认 ~/Documents/Neverwinter Nights/nwn_cht.log）
export NWN_CHT_DUMP=/tmp/dumps       # 把烘焙好的字形图集按 RGBA 落盘（.raw，可用 ImageMagick 转 PNG）
```

日志会打印前 8 次 `TextOut` 的原始字节、前 12 次 `FromUTF8` 直通、缺字码点、每块图集尺寸与探针码点 UV。

## 参考与致谢

- [firefoxmmx2/nwnee-zh](https://github.com/firefoxmmx2/nwnee-zh) —— Linux LD_PRELOAD 同思路实现，其 `docs/patches.md` 解释了引擎 cp1252 UTF-8 边界转码的成因（本钩子的 ToUTF8/FromUTF8 直通设计参照自它）。
- [aoyegudu/NWN-EE-CN](https://github.com/aoyegudu/NWN-EE-CN) —— Windows `version.dll` 简体补丁；其 v163 release 提供本方案使用的全部文本/字体数据。
- [wonilclone/nwn_ee_korean](https://github.com/wonilclone/nwn_ee_korean) —— 韩国社区 Windows 版同类方案（字形范围 + 图集扩容）。
- Mymag/企鵝 2020 补丁（巴哈姆特）—— 早期繁体数据源。

《Neverwinter Nights》版权归 Beamdog / BioWare / Wizards of the Coast。本仓库为个人学习研究性质的非官方第三方工具，不含任何游戏资源；使用前请自备正版游戏与合法汉化资源。

## 许可

MIT，见 [LICENSE](LICENSE)。
