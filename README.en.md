<p align="center">
  <img src="site/assets/icon.png" alt="Vellora" width="88">
</p>

<h1 align="center">Vellora</h1>

<p align="center"><b>Open it finished. Edit it where you read it.</b></p>

<p align="center">An open-source, native Markdown editor · Windows · Linux · macOS (preview)</p>

<p align="center">
  <a href="https://github.com/mirad-tech/vellora/releases/latest"><b>Download latest</b></a> ·
  <a href="https://mirad-tech.github.io/vellora/docs.html?lang=en">Interactive demo</a> ·
  <a href="https://mirad-tech.github.io/vellora/?lang=en">Website</a> ·
  <a href="https://github.com/mirad-tech/vellora/issues">Report an issue</a> ·
  <a href="README.md">简体中文</a>
</p>

<p align="center">
  <a href="https://github.com/mirad-tech/vellora/releases/latest"><img src="https://img.shields.io/github/v/release/mirad-tech/vellora?style=flat-square&amp;color=C2410C&amp;logo=github&amp;label=release" alt="release"></a>
  <a href="https://github.com/mirad-tech/vellora/releases"><img src="https://img.shields.io/github/downloads/mirad-tech/vellora/total?style=flat-square&amp;color=1677FF&amp;label=downloads" alt="downloads"></a>
  <a href="https://github.com/mirad-tech/vellora/stargazers"><img src="https://img.shields.io/github/stars/mirad-tech/vellora?style=flat-square&amp;color=B88718&amp;label=stars" alt="stars"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/mirad-tech/vellora?style=flat-square&amp;color=81B950" alt="license"></a>
  <a href="https://chineseindie.com/projects/vellora"><img src="https://chineseindie.com/badge.svg" alt="Featured on Chinese Indie" height="20"></a>
</p>

<p align="center">
  <a href="https://mirad-tech.github.io/vellora/docs.html?lang=en">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="site/assets/shot-dark-en.jpg">
      <img src="site/assets/shot-light-en.jpg" alt="Open the Vellora interactive demo: a file tree on the left, a rendered document on the right" width="840">
    </picture>
  </a>
</p>

Vellora opens Markdown as a typeset document you can edit in place, with `F6` for the source. A C++ / Qt 6 interface on a Rust core: quick to start, light on memory, offline by default.

## ✨ Features

- 📝 **Edit what you see.** Write straight into the rendered page and flip to source any time.
- 🗂️ **A whole folder in one window.** Tabs, several folders, a file tree and an outline; renaming or moving never interrupts your edit.
- 🔗 **Link your notes.** `[[Wiki links]]` with suggestions, jumps and backlinks, updated when you rename.
- 🧮 **Maths and code that look right.** LaTeX formulas, syntax highlighting, callouts, task lists and tables.
- 📤 **Export, ready to share.** Right-click **Export…** or press `Ctrl+Shift+E` to open the same preview window for HTML, PDF or one long PNG. Tune options per format and remember defaults; oversized PNGs cannot be exported.
- 💾 **Recover earlier drafts.** Auto-save and local history are on by default. Right-click to browse versions, compare changes, preview, restore as a draft or save a copy. Restoring leaves the file untouched until you edit again or save.
- **Handle external edits.** Vellora asks by default and optionally auto-reloads clean files. With an unsaved draft it always asks, letting you view the diff, keep your draft, reload or save a copy.
- **Share text and images.** Images stay separate by default. Right-click to pick local images and embed them at the cursor, extract embedded images in a batch, or collapse Base64 in source view. Right-click selected text to make a card, choose a template, adjust margins and add an attribution, then copy or save a high-resolution PNG.
- 🎨 **Make it yours.** Light, dark or follow the system; text size, reading width and every shortcut can be changed.

## 📦 Download

Grab the file for your system from the [latest release](https://github.com/mirad-tech/vellora/releases/latest):

| System | Download |
| --- | --- |
| Windows 10 / 11 x64 | `Vellora-Setup-<version>.exe` installer, or `portable-x64.zip` |
| Windows 11 ARM64 (Snapdragon and other Arm PCs) | `Vellora-Setup-<version>-arm64.exe` installer, or `portable-arm64.zip` (from the next release) |
| Linux x86_64 / ARM64 | `x86_64.AppImage` / `aarch64.AppImage` |
| Linux x86_64 (Flatpak) | `x86_64.flatpak` · Requires the KDE runtime from Flathub during installation |
| macOS (Apple silicon / Intel) | `macos.dmg` (preview) |

<details>
<summary>Windows says "Windows protected your PC"?</summary>

The installer isn't code-signed yet, so Windows may warn about an unknown publisher. Download only from this repository's releases, check the SHA-256 on the release page, then choose "More info → Run anyway". The portable build just needs unzipping; run `vellora.exe` and settings stay in that folder.
</details>

<details>
<summary>Linux: how do I run the AppImage?</summary>

```sh
chmod +x Vellora-*-x86_64.AppImage
./Vellora-*-x86_64.AppImage
```

x86_64 needs glibc 2.35+ (Ubuntu 22.04 and later); ARM64 needs glibc 2.39+ (Ubuntu 24.04 and later). Updates install from inside the app.
</details>

<details>
<summary>macOS: won't open the first time?</summary>

Drag Vellora into Applications, then right-click it and choose Open the first time. If it's still blocked, go to System Settings → Privacy & Security and click Open Anyway. The preview isn't notarized by Apple.
</details>

## 🚀 Getting started

1. **Open a folder.** Click Open to pick a `.md` file, or add your whole notes folder to the sidebar.
2. **Just write.** Edit in the page, `F6` for source, `Ctrl+Shift+L` to see what links here.
3. **Send it off.** Right-click **Export…** or press `Ctrl+Shift+E` to open the export preview window (HTML, PDF or a long PNG); `Ctrl+,` opens Settings.

With local history enabled, Vellora writes snapshots in order in the background. Before discarding changes and reloading, it checks that the last saved version and your draft are both in history if they differ. If either write fails or exceeds the size limit, Vellora asks before continuing.

History is stored as plain text on this device. Each snapshot can be up to 16 MiB. Larger documents still save normally. Each file keeps up to 50 versions totalling 64 MiB, favouring versions from different periods as space runs low. Continuous auto-save adds at most one snapshot per minute, or one every five minutes for snapshots of 2 MiB or more. Above 256 MiB in total, Vellora removes older versions, starting with large ones. It keeps the latest snapshot of every file, so storage can exceed 256 MiB.

Stop recording or clear all history in Settings → Editing, or clear a single document’s history in Version history. Moving a document to the recycle bin keeps its history; permanent deletion asks whether to clear history when any exists.

Extracted images go in the document folder or a subfolder and never overwrite existing files. Undo restores the embedded images in the document and leaves the extracted files on disk.

## 🛠️ Development

Vellora is built with **C++ / Qt 6 and Rust 1.88+**: Qt draws the interface, Rust handles Markdown parsing and file I/O.

```sh
git clone https://github.com/mirad-tech/vellora.git
cd vellora
./qt-app/build.sh --test        # Linux / macOS
```

On Windows, run `.\qt-app\build.ps1 -QtRoot 'C:\Qt\6.12.1\msvc2022_64' -Test`. Dependencies and packaging are in the [packaging guide](installer/README.md).

## 🤝 Contributing

Found a problem? [Open an issue](https://github.com/mirad-tech/vellora/issues) with your system, Vellora version and steps to reproduce. Please read the [contributing guide](CONTRIBUTING.md) before sending code.

## 📄 License

[MIT](LICENSE). Qt and other third-party components keep their own licences.
