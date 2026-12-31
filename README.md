# cclean 3.0

**Windows x64 免安装 C 盘缓存清理工具。** 先看哪些应用占用了空间，双击查看文件，再勾选要清理的项目。纯 C / Win32 实现，无需联网，不在后台常驻。

**[下载 cclean v3.0.0 免安装包（Windows x64）](https://github.com/stardust-ovo/cclean/releases/download/v3.0.0/cclean-v3.0.0-win64.zip)** · [版本说明与单独下载](https://github.com/stardust-ovo/cclean/releases/tag/v3.0.0) · [SHA256 校验文件](https://github.com/stardust-ovo/cclean/releases/download/v3.0.0/SHA256SUMS.txt)

## 第一次使用

1. 解压 ZIP，双击 `cclean-app.exe`。启动后自动扫描，默认不勾选任何项目。
2. 双击项目查看文件明细。用户和 Windows 临时目录默认保护最近 3 天的文件，也可选择 7 天或不限。个别规则有更长保护期。
3. 勾选要清理的项目，点击「清理勾选项」，核对文件数和大小后确认。切换深档或提升权限后需要重新选择。

> **清理会永久删除文件，不进回收站。** 取消只能停止后续操作。首次使用建议保留默认保护期，关闭相关应用，暂不启用深档。

## 3.0 有哪些变化

| 功能 | 使用体验 |
| --- | --- |
| 按预览清单清理 | 仅处理 C 盘上已勾选项目中的文件。预览后新增、替换或修改的文件会跳过。 |
| 选择与进度 | 支持全选、反选和查看明细，扫描与清理都可取消。 |
| 重复扫描 | 同一窗口内，用户临时目录未发生变化时，最多复用 30 秒的结果。其他目录重新扫描。 |
| 内存压力调度 | 通常双路并行。压力升高时切至单路，恢复后若两路都有剩余工作，可在本次扫描中继续并行。 |

<details>
<summary>扫描阈值和清单限制</summary>

可用内存低于 1536 MiB 或系统内存提交比例达到 90% 时降载。可用内存至少 3072 MiB 且提交比例不超过 80% 时恢复。扫描约每 250 毫秒在目录或读取批次边界检查压力，耗时的系统调用可能延迟切换。

清单保存在内存中。文件记录超过 96 MiB 或单条规则超过 30 万条记录时中止扫描。无法访问的目录计入未读，重复命中的文件归第一条命中规则。清理后保留空目录，摘要写入程序同目录的 `cclean.log`。

</details>

程序未签名。可在下载目录运行 `Get-FileHash .\cclean-v3.0.0-win64.zip -Algorithm SHA256`，与上方校验文件中的同名条目比对。请保留 Windows 安全设置。

## 命令行版

在解压目录打开 PowerShell，以下命令只预览或显示帮助。

```powershell
.\cclean.exe /preview          # 默认保护最近 3 天的临时文件
.\cclean.exe /preview /days:7  # 可选 0、3、7，0 表示不限
.\cclean.exe /preview /deep    # 查看深档项目
.\cclean.exe /?                # 查看帮助
```

直接运行 `cclean.exe` 会先预览，再询问是否清理。**`/yes` 会跳过确认**。`/dism` 会在清理后额外调用 Windows 组件清理工具，需要管理员权限。

从源码构建时，程序位于 `bin\`，也可用 `run.cmd` 转发参数。`/elevate` 请求管理员权限，`/noelevate` 关闭交互式提权询问。

## 它清理什么

规则集中在 `src/cclean.c` 的 `g_rules[]`，一条规则一行，**不扫描全盘、不靠启发式猜目录**。

- **临时文件与系统缓存**：用户 Temp、Windows Temp、Windows 更新下载缓存、传递优化缓存、Windows 日志、WER 错误报告、崩溃转储、INetCache、缩略图/图标缓存。
- **图形缓存**：NVIDIA、DirectX、AMD/Intel 着色器缓存。
- **应用缓存**：Chrome、Edge、夸克浏览器缓存；Steam 内嵌浏览器缓存；QQ / QQEX / 微信新客户端的日志与临时目录；网易云音乐、哔哩哔哩直播姬、剪映、Lenovo Device Center 的缓存；Microsoft Store 应用缓存；类型化的 Electron/Chromium 缓存目录。
- **开发与包管理缓存**：VS Code 缓存、npm / Yarn / pnpm 元数据缓存、pip / uv 缓存、Go 构建缓存、Tectonic 缓存、7 天前的更新器安装包等。
- **仅 `/deep` 或勾选「包含深档」才处理**：Rust / Gradle 依赖缓存、Conda / Mamba 包缓存、ProgramData Package Cache、Windows Prefetch、字体缓存、Panther 安装日志、Playwright 浏览器、HuggingFace / PyTorch / gdown 缓存、`Windows.old` 等旧系统回滚目录。

预览显示文件的逻辑大小。磁盘实际可用空间还会受到文件占用、压缩和其他程序读写的影响。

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

没有软件能保证「绝对零误删」。请保留重要数据备份，首次使用先跑 `/preview`，深档按需开启；想了解细节直接读 `src/cclean.c` 和 `src/manifest.h`。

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

`build.ps1 -Candidate` 在 build/v3 生成两个入口并运行隔离测试。省略 -Candidate 会在测试成功后更新 bin。隔离测试要求用户目录在 C 盘。可另行运行以下调度测试，使用自建样本和模拟压力读数，退出码 5 表示当前内存余量不足，测试未启动。

```powershell
gcc -O2 -o build/v3/scan-pressure.exe test/scan_pressure.c -lpsapi
.\build\v3\scan-pressure.exe
```

v3.0.0 发布构建通过原有回归、隐藏窗口测试和 15 组调度测试。压力测试使用模拟内存读数与实际 Windows 线程，未对整机施加高压。

## 仓库结构

```text
src/cclean.c              清理引擎、白名单规则、拒绝清单与命令行入口
src/manifest.h            文件清单、身份核验和压力调度
test/scan_pressure.c      隔离调度测试
test/test_v3.c            清单与隐藏窗口回归测试
test/bench.c              只读扫描基准测试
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
