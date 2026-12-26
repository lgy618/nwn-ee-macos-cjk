# 自带模组（付费 DLC）汉化工具

把 NWN:EE 的 8 个自带模组（拥王者、暗影守卫、女巫之殇、冠军竞技赛、黑暗游侠的宝藏、
埃雷莫之风、继嗣为人、无冬象棋）与 3 个资源包（`km/sg/ww_resources.hak`）的
玩家可见文本换成简体中文。

译文来源：改造研（kaizouken.com）8193.37-17 繁中 MOD 的 TSV 表，OpenCC `t2s` 转简体。
覆盖率：玩家可见文本 100%（26,650/26,650 条）。

## 用法

```sh
pip install opencc-python-reimplemented
cd tools/premium
python3 build_map.py /path/to/nwn_cjk /tmp/premium_map.json
python3 translate_premium.py /tmp/premium_map.json "$GAME"
python3 translate_premium.py --restore "$GAME"     # 还原
```

- `erf.py` / `gff.py` —— NWN ERF v1 + GFF V3.2 读写（本地副本，避免外部依赖）
- `build_map.py` —— kaizouken TSV（字面 `\n` 转义、Unicode 标点）→ 英→简 JSON
- `apply_premium.py` —— 按 GFF 字段写入译文（只动玩家可见 label）
- `translate_premium.py` —— 备份 + 批量处理 + 结构校验 + 安装/还原

## 注意

- 8 个 `.mod` 里只有脚本 + `GIT` + `IFO`，对话/物品/区域文本全在
  `data/hk/{km,sg,ww}_resources.hak` 里，两边都要处理。
- 译文版权归改造研作者，仅供个人使用，请勿二次分发译文数据。
