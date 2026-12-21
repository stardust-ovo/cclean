# cclean

**给 Windows C 盘做一次可控的缓存清理。** 纯 Win32 / C 编写的单文件工具：白名单驱动、不联网、零第三方运行时，带桌面窗口和命令行两个入口。

Windows x64 · C（Win32 API）· [MIT](LICENSE)

> **先读这一句：cclean 清理的缓存是永久删除，不进回收站。** 默认模式只预览、确认后才删除；请先看清单，不确定的项目不要清。`/deep` 会删掉需要重新下载或重建的缓存。

## 下载与上手

从 Releases 下载 `cclean-v2.2.1-win64.zip`，核对 `SHA256SUMS.txt` 后解压。

### 桌面版

1. 双击 `cclean-app.exe`，程序启动后自动扫描并列出可清理项。
2. 每行显示项目、可清理体积、文件数和备注；系统级项目需要管理员权限。
3. 需要清理深档时勾选「包含深档」重新扫描；深档项目会标出。
4. 点击「清理以上项目」→ 核对弹窗里的项数、体积 → 确认后执行。
5. 如需清理需要管理员权限的项目，点「以管理员身份运行」并通过 UAC。

桌面版按当前列表**整体清理**，不提供逐项勾选；只有「是否包含深档」一个范围开关。日志追加在 exe 同目录的 `cclean.log`。

程序没有代码签名。Windows SmartScreen 可能显示「未知发布者」；请核对哈希或从源码自行构建，不要为了运行它关闭系统安全设置。

### 命令行版

```powershell
.\bin\cclean.exe /preview          # 只读：列出清单和合计，不删除任何文件
.\bin\cclean.exe                   # 先预览，再交互确认
.\bin\cclean.exe /preview /deep    # 连同深档项目一起查看（仍不删除）
.\bin\cclean.exe /yes              # 不询问直接清理默认档（危险，适合计划任务）
.\bin\cclean.exe /yes /deep        # 连深档一起清理（更激进的重新下载范围）
.\bin\cclean.exe /dism             # 清理后追加 DISM 组件清理（需管理员，耗时较长）
.\bin\cclean.exe /?                # 帮助
```

`run.cmd` 会把参数转发给 `bin\cclean.exe`。`/elevate` 用于直接以管理员身份重新启动；`/noelevate` 让交互模式不询问提权。

> 路径说明：以上是源码仓库构建后的位置（`bin\` 下）。从 Release ZIP 解压后，`cclean.exe` 和 `cclean-app.exe` 就在解压根目录，把 `.\bin\cclean.exe` 换成 `.\cclean.exe` 即可。

## 它清理什么

规则集中在 `src/cclean.c` 的 `g_rules[]`，一条规则一行，**不扫描全盘、不靠启发式猜目录**。

- **临时文件与系统缓存**：用户 Temp、Windows Temp、Windows 更新下载缓存、传递优化缓存、Windows 日志、WER 错误报告、崩溃转储、INetCache、缩略图/图标缓存。
- **图形缓存**：NVIDIA、DirectX、AMD/Intel 着色器缓存。
- **应用缓存**：Chrome、Edge、夸克浏览器缓存；Steam 内嵌浏览器缓存；QQ / QQEX / 微信新客户端的日志与临时目录；网易云音乐、哔哩哔哩直播姬、剪映、Lenovo Device Center 的缓存；Microsoft Store 应用缓存；类型化的 Electron/Chromium 缓存目录。
- **开发与包管理缓存**：VS Code 缓存、npm / Yarn / pnpm 元数据缓存、pip / uv 缓存、Go 构建缓存、Tectonic 缓存、7 天前的更新器安装包等。
- **仅 `/deep` 或勾选「包含深档」才处理**：Rust / Gradle 依赖缓存、Conda / Mamba 包缓存、ProgramData Package Cache、Windows Prefetch、字体缓存、Panther 安装日志、Playwright 浏览器、HuggingFace / PyTorch / gdown 缓存、`Windows.old` 等旧系统回滚目录。

不同电脑装了什么，预览结果就不同。作者开发机的日志里，2026-12-15 一次清理删除文件合计 30.98 GB（57,359 个文件，跳过 596 个；当日 C 盘可用空间从 32.62 GB 变为 48.63 GB，后台活动与系统缓存会让可用空间增量小于删除合计）；2026-12-21 00:21 一次桌面默认档清理删除合计 16.07 GB。日志里的「释放」是删除文件大小之和，**不是每台电脑的承诺，也不等于 C 盘可用空间同幅增加**。

## 安全边界

cclean 会永久删除文件，因此删除路径经过多层约束：

1. **硬编码白名单**：只处理源码里点名的缓存目录，不遍历用户数据做「智能猜测」。
2. **两级拒绝清单**：Windows、Program Files、ProgramData 等机器级敏感目录；以及任意账户下的 Documents、Desktop、Downloads、OneDrive、`.ssh`、`.gnupg`、`.codex`、`.dsh`、pnpm store 等用户数据目录。
3. **规范化复核**：删除前用 `GetFinalPathNameByHandleW` 解析真实路径，再查一次拒绝清单。
4. **不跟重解析点**：目标目录或其内部遇到 junction / symlink 直接跳过；递归统一用扩展长度路径并共用堆缓冲。
5. **规则形状检查**：禁止盘符根目录、禁止末段只有通配符的「扫光一层」模式。
6. **能删才删，不硬来**：被占用、无权限的文件只跳过并计数，不中断、不强删。
7. **默认只读预览**：`/preview` 完全不动文件；`/yes` 才会跳过确认。
8. **本地运行**：无网络请求、无遥测、无上传；只在本机读写缓存和同目录日志。

没有软件能保证「绝对零误删」。请保留重要数据备份，首次使用先跑 `/preview`，深档按需开启；想了解细节直接读 `src/cclean.c`（约 1,400 行）。

### 已知限制

- 只支持 Windows，当前 Release 为 x64；其他架构需自行编译。
- 白名单面向常见的 Chromium 系应用和中文常用客户端，不是通用垃圾清理引擎。
- `/deep` 里的项目删后会重新下载/重建：例如 ProgramData Package Cache 可能影响某些安装器的修复/卸载缓存，Playwright / HuggingFace / PyTorch 缓存重新使用时需要再下载。
- 界面与日志为中文。
- 没有自动更新，也不驻留后台。

## 从源码构建

需要 [w64devkit](https://github.com/skeeto/w64devkit)（或其它带 `gcc.exe` / `windres.exe` 的 MinGW-w64），并让它们在 `PATH` 上；也可以用环境变量 `CC` 指向 `gcc.exe` 的完整路径。

```powershell
git clone https://github.com/stardust-ovo/cclean.git
cd cclean
powershell -File .\build.ps1
```

`build.ps1` 依次编译 `bin\cclean.exe`、`bin\cclean-app.exe`、`test\test_deep.exe`，然后运行回归测试；测试通过输出 `PASS`、退出码 0。编译器只会来自 `PATH` 或 `CC`，脚本里没有写死某台电脑的路径。

开发机实测（v2.2.1，gcc 16.2.0，Windows PowerShell 5.1）：构建退出码 0，回归 `PASS`；产物 `cclean.exe` 86,528 字节，`cclean-app.exe` 151,552 字节。回归覆盖 80 层深目录与长路径、通配匹配、规则形状、只读文件与占用文件删除，以及多用户名的拒绝清单边界。

## 仓库结构

```text
src/cclean.c              清理引擎、白名单规则、拒绝清单与命令行入口
src/cclean_gui.c          纯 Win32 桌面窗口，复用同一套引擎
src/cclean_gui.rc         图标与 manifest 资源
src/cclean_gui.manifest   comctl32 v6 清单
assets/clean-disk.ico     应用图标
test/test_deep.c          回归测试（直接包含引擎源码测试内部函数）
build.ps1                 一键编译＋测试
run.cmd                   命令行启动封装
CHANGELOG.md              版本记录
LICENSE                   MIT
```

修改规则或行为后必须重跑 `build.ps1`，并至少手动运行一次 `cclean.exe /preview` 与 `cclean.exe /preview /deep`。新增规则必须保留拒绝清单、规范化复核与默认预览语义。

## 许可

[MIT](LICENSE)。使用本工具造成的磁盘空间变化或数据删除由使用者自行判断和承担；提交问题时请附 Windows 版本、cclean 版本、完整命令和预览输出（可打码用户名），**不要公开未脱敏的日志**。
