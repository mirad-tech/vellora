# Flatpak

`io.github.mirad_tech.Vellora.yml` 用 KDE 运行时构建 Vellora，Rust 依赖来自 `cargo-sources.json`，离线构建。

本地构建：

```sh
flatpak-builder --user --install --force-clean --install-deps-from=flathub \
  build-dir packaging/flatpak/io.github.mirad_tech.Vellora.yml
flatpak run io.github.mirad_tech.Vellora
```

`Cargo.lock` 变化后重新生成依赖清单（CI 会检查两者一致）：

```sh
python3 flatpak-cargo-generator.py Cargo.lock -o packaging/flatpak/cargo-sources.json
```

`flatpak-cargo-generator.py` 来自 flatpak/flatpak-builder-tools。

提交到 Flathub 时，把源码从 `type: dir` 换成带 `tag` 和 `commit` 的 `type: git`，并把 `cargo-sources.json` 一起放进 flathub 的仓库。发新版时在 `installer/linux/io.github.mirad_tech.Vellora.metainfo.xml` 的 `<releases>` 里加一行。
