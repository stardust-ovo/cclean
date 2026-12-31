# 更新记录

本项目遵循语义化版本；日期为发布日期（Asia/Shanghai）。

## v3.0.0 — 2026-12-31 源码版

- 仅 C 盘，按预览归属和文件身份执行，目录保留。
- 临时保护分三档，增加全选、反选、明细、进度与取消。
- 两路扫描，窗口短时复用用户 Temp，内存紧张时切到单路，恢复后同轮继续并行。

## v2.2.1 — 2026-12-21

首个面向公众的发布版本。

### 修复与可移植性

- **用户敏感目录保护不再绑定开发者用户名。** 原先把 `C:\Users\<name>\Documents` 等路径写死为一个账户名；现在对任意 `C:\Users\<name>` 统一生效，覆盖 Documents、Desktop、Downloads、OneDrive、`.ssh`、`.gnupg`、`.codex`、`.dsh`、pnpm store 等目录。路径统一大小写与斜杠后再匹配，并检查目录边界（`DocumentsBackup` 不会被误判为 `Documents`）。
- **构建脚本去掉本机绝对路径。** `build.ps1` 通过 `PATH` 或 `CC` 查找 `gcc.exe` / `windres.exe`，脚本为纯 ASCII，可在其他 Windows 机器上重建。
- 回归测试改用通用用户名并补充边界用例；测试临时目录放在测试 exe 同目录，不依赖固定盘符或仓库路径。

### 发布物

- `cclean.exe`（命令行）与 `cclean-app.exe`（桌面版），Windows x64。
- MIT 许可、公开 README、安全说明与 SHA256SUMS。

## v2.2 — 2026-12-15

- 新增纯 Win32 桌面窗口：自动扫描列表、体积排序、深档勾选、确认框、管理员重启、日志追加。
- 新增清理规则：Chrome 端侧模型缓存、Lenovo Device Center CEF 缓存、QQ 内嵌浏览器缓存、Tectonic 缓存；深档新增 Mamba/Conda 与 ProgramData Package Cache。
- 修复 `Windows\Temp` 与 ProgramData WER 被拒绝清单误伤而不生效的问题；规则表去重；只读缓存先清只读属性再删；宽字符日志格式化修正。

## v2.1 — 2026-11-14

- 增加 Edge 更新器缓存、npm / Yarn、VS Code 用户级缓存、Windows 安装器缓存、系统 WER、Rust / Gradle、Windows.old 等规则。
- 新增 `/dism` 追加组件清理开关。

## v2.0 — 2026-10-14

- 白名单引擎重写：硬编码规则表、前缀/精确拒绝清单、规范化路径复核、重解析点跳过、深目录共用堆缓冲与长路径扩展前缀、默认预览后确认、提权重启动。
