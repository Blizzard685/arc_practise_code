# 导入器测试夹具

`tests/run_host_tests.py` 的导入器那一段需要**至少 7 个**自制谱包当夹具。

放这里就行：把任意 7 个 `.arcpkg` 或裸谱面 `.zip` 丢进本目录（也可以建
`arcpkg-samples/` 与 `raw-zip-samples/` 两个子目录分别放）。

- `.arcpkg` = 一个 zip，内含 `index.yml` + `<目录>/project.arcproj` + `.aff` + `base.ogg` + `base.jpg`
- 裸 zip = 内含 `songlist` 或 `songlist.json`（形状必须是 `{"songs":[...]}`）与 `.aff` / 音频 / 封面

任意第三方自制谱包都能用，格式是公开的。**这些夹具只是测试输入，不进产物。**

找不到 7 个时脚本会以 `SKIP: importer suite needs at least 7 package fixtures ...` 退出——
**这是"没跑"，不是"跑过了"**，绿色行数也会少于文档里说的 21 行。
