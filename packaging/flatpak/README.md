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

Vellora 不上架 Flathub；发布页提供由 CI 编出的 x86_64 离线包（`.flatpak`），安装时需要 Flathub 上的 KDE 运行时。发新版时在 `installer/linux/io.github.mirad_tech.Vellora.metainfo.xml` 的 `<releases>` 里加一行。
