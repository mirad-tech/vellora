<p align="center">
  <img src="site/assets/icon.png" alt="Vellora" width="88">
</p>

<h1 align="center">Vellora</h1>

<p align="center"><b>打开就是成稿，看到哪改到哪</b></p>

<p align="center">
  开源的原生 Markdown 编辑器 · Windows · Linux · macOS（预览）<br>
  A native, open-source Markdown editor. Edit formatted text offline or press F6 to see the source.
</p>

<p align="center">
  <a href="https://github.com/mirad-tech/vellora/releases/latest"><b>下载最新版</b></a> ·
  <a href="https://mirad-tech.github.io/vellora/docs.html?lang=zh">在线体验</a> ·
  <a href="https://mirad-tech.github.io/vellora/">官网</a> ·
  <a href="https://github.com/mirad-tech/vellora/issues">反馈问题</a> ·
  <a href="README.en.md">English</a>
</p>

<p align="center">
  <a href="https://github.com/mirad-tech/vellora/releases/latest"><img src="https://img.shields.io/github/v/release/mirad-tech/vellora?style=flat-square&amp;color=C2410C&amp;logo=github&amp;label=release" alt="release"></a>
  <a href="https://github.com/mirad-tech/vellora/releases"><img src="https://img.shields.io/github/downloads/mirad-tech/vellora/total?style=flat-square&amp;color=1677FF&amp;label=downloads" alt="downloads"></a>
  <a href="https://github.com/mirad-tech/vellora/stargazers"><img src="https://img.shields.io/github/stars/mirad-tech/vellora?style=flat-square&amp;color=B88718&amp;label=stars" alt="stars"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/mirad-tech/vellora?style=flat-square&amp;color=81B950" alt="license"></a>
  <a href="https://chineseindie.com/projects/vellora"><img src="https://chineseindie.com/badge.svg" alt="Featured on Chinese Indie" height="20"></a>
</p>

<p align="center">
  <a href="https://mirad-tech.github.io/vellora/docs.html?lang=zh">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="site/assets/shot-dark-zh.jpg">
      <img src="site/assets/shot-light-zh.jpg" alt="打开 Vellora 交互演示：左侧文件树，右侧是排版好的文档" width="840">
    </picture>
  </a>
</p>

Vellora 打开 Markdown 就是排好版的文档，直接在上面改，按 `F6` 看源码。界面用 C++ / Qt 6，内核用 Rust，启动快、占用小，默认不联网。

## ✨ 特性

- 📝 **所见即所改。** 在排版好的正文里直接编辑，随时切换源码。
- 🗂️ **一个窗口管住整个文件夹。** 多标签页、多个文件夹、文件树和大纲，重命名、移动都不打断编辑。
- 🔗 **把笔记连起来。** `[[双链]]` 补全、跳转、反向链接，改名时链接一起更新。
- 🧮 **公式和代码照样好看。** LaTeX 公式、代码高亮、提示块、任务列表、表格。
- 📤 **导出拿去就能用。** 右键「导出…」或按 `Ctrl+Shift+E` 打开同一预览窗口，支持 HTML、PDF 和 PNG 长图，各格式选项可调并可记住默认；超高 PNG 无法导出。
- 💾 **找回旧稿。** 自动保存和本地历史默认开启。右键选「历史版本」可查看增删行、预览、恢复为草稿或另存。恢复后，继续编辑或手动保存才会写回文件。
- **处理外部修改。** 默认询问，可在设置中改为无草稿时自动重载；有未保存草稿时始终询问，可查看差异、保留草稿、重新加载或另存。
- **带图分享。** 图片默认独立存放。右键可选择本地图片直接内嵌到光标处，或批量提取内嵌图片，源码里可折叠 Base64。选中文字后右键「生成分享卡片」，选模板、调边距、加署名，再复制或保存高清 PNG。
- 🎨 **按你的习惯来。** 浅色、深色、跟随系统，字号、阅读宽度、快捷键都能改；中文输入与段首缩进友好。

## 📦 下载安装

到 [最新发布页](https://github.com/mirad-tech/vellora/releases/latest) 下载对应系统的文件：

| 系统 | 下载 |
| --- | --- |
| Windows 10 / 11 x64 | `Vellora-Setup-版本号.exe` 安装版，或 `portable-x64.zip` 便携版 |
| Windows 11 ARM64（骁龙等 ARM 处理器） | `Vellora-Setup-版本号-arm64.exe` 安装版，或 `portable-arm64.zip` 便携版（下一版起提供） |
| Linux x86_64 / ARM64 | `x86_64.AppImage` / `aarch64.AppImage` |
| Linux x86_64（Flatpak） | `x86_64.flatpak`，安装时需要 Flathub 提供的 KDE 运行时 |
| macOS（Apple 芯片 / Intel） | `macos.dmg`（预览版） |

<details>
<summary>Windows 提示「已保护你的电脑」怎么办？</summary>

安装包尚未数字签名，Windows 可能提示未知发布者。请只从本仓库发布页下载，核对发布页上的 SHA256 后，再点「更多信息 → 仍要运行」。便携版解压后运行 `vellora.exe` 即可，设置保存在同一文件夹。
</details>

<details>
<summary>Linux：AppImage 怎么运行？</summary>

```sh
chmod +x Vellora-*-x86_64.AppImage
./Vellora-*-x86_64.AppImage
```

x86_64 需要 glibc 2.35+（Ubuntu 22.04 起），ARM64 需要 glibc 2.39+（Ubuntu 24.04 起）。应用内可直接更新。
</details>

<details>
<summary>macOS：第一次打不开？</summary>

把 Vellora 拖进「应用程序」，第一次右键点它选「打开」。仍被拦截时，到「系统设置 → 隐私与安全性」点「仍要打开」。预览版未经 Apple 公证。
</details>

## 🚀 开始使用

1. **打开文件夹。** 点「打开」选一个 `.md` 文件，或把整个笔记文件夹加到侧边栏。
2. **直接写。** 在正文里改，`F6` 切源码，`Ctrl+Shift+L` 看谁链接了这篇。
3. **交出去。** 右键「导出…」或按 `Ctrl+Shift+E` 打开导出预览窗口（HTML、PDF 或 PNG 长图）；`Ctrl+,` 打开设置。

开启本地历史后，Vellora 在后台依次写入快照。选择「放弃更改并重新加载」时，会先确认最后保存版和草稿已保留（内容相同只存一份）；写入失败或超限时会询问是否继续。

历史以明文保存在本机。单份上限 16 MiB，超过时仍可正常保存文档。每个文件最多保留 50 份、合计 64 MiB，空间紧张时优先保留不同时间段的版本。连续自动保存时，每分钟最多新增一份快照，2 MiB 及以上的快照改为每 5 分钟最多一份。总量超过 256 MiB 时会优先清理较大的旧版本；每个文件的最新一份都会保留，因此实际占用可能超过 256 MiB。

在「设置 → 编辑」可停止记录或清除全部历史，也可在「历史版本」中只清除当前文档的记录。移入回收站会保留历史；永久删除且存在历史时，可选择是否一并清除。

图片提取到文档目录或其子目录，不覆盖同名文件。撤销提取会恢复文档中的内嵌图片，已写入的图片文件会保留。

## 🛠️ 开发

Vellora 用 **C++ / Qt 6 和 Rust 1.88+** 构建，Qt 负责界面，Rust 负责 Markdown 解析与文件读写。

```sh
git clone https://github.com/mirad-tech/vellora.git
cd vellora
./qt-app/build.sh --test        # Linux / macOS
```

Windows 用 `.\qt-app\build.ps1 -QtRoot 'C:\Qt\6.12.1\msvc2022_64' -Test`。依赖和打包见 [打包与安装说明](installer/README.md)。

## 🤝 参与贡献

遇到问题请 [提交 Issue](https://github.com/mirad-tech/vellora/issues)，附上系统、Vellora 版本和复现步骤。提交代码前请先读 [贡献指南](CONTRIBUTING.md)。

## 📄 许可证

[MIT](LICENSE)。Qt 与其他第三方组件遵循各自许可证。
