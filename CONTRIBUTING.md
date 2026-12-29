# 🤝 参与贡献

中文 | [English](#-contributing)

问题、建议和代码都欢迎。

## 🐞 报告问题

- 先搜一下 [Issues](https://github.com/mirad-tech/vellora/issues)，避免重复。
- 用「故障报告」或「功能建议」模板，写清版本、系统和复现步骤。
- 安全问题不要公开提 Issue，见 [SECURITY.md](SECURITY.md)。

## 🛠️ 本地开发

依赖与打包见 [打包与安装说明](installer/README.md)，提交前跑通测试：

| 系统 | 命令 |
| --- | --- |
| Windows | `.\qt-app\build.ps1 -QtRoot <Qt 路径> -Test`（只查 Rust 用 `.\tools\check.ps1`） |
| Linux / macOS | `./qt-app/build.sh --test`（macOS 用 `QMAKE=<Qt>/bin/qmake` 指定 Qt） |

## 📏 约定

- **Rust**：`cargo fmt`，`cargo clippy --workspace --all-targets -- -D warnings` 无警告。
- **C++**：按仓库的 `.clang-format`。
- **界面文字**：同步在 `qt-app/translations/vellora_en.ts` 补英文，运行 `python tools/check_translations.py`。英文要自然简短，放不下就缩写，不改布局。
- **版本号**：不要改，发版时由维护者统一改。

## 📬 提交 PR

1. 从 `main` 新建分支，一个 PR 只做一件事，提交说明用英文简短写清改动。
2. 按模板填写说明和自查清单。
3. 必需检查全部通过后由维护者合并；只改 `.md` 的 PR 会跳过编译测试。

代码以 [MIT 许可证](LICENSE) 授权，参与即表示同意 [行为准则](CODE_OF_CONDUCT.md)。

---

# 🤝 Contributing

Bug reports, ideas and code are all welcome.

## 🐞 Reporting issues

- Search the [Issues](https://github.com/mirad-tech/vellora/issues) first to avoid duplicates.
- Use the "Bug report" or "Feature request" template with your version, OS and steps to reproduce.
- Don't open public issues for security problems; see [SECURITY.md](SECURITY.md).

## 🛠️ Local development

Dependencies and packaging are in the [packaging guide](installer/README.md). Run the tests before you submit:

| System | Command |
| --- | --- |
| Windows | `.\qt-app\build.ps1 -QtRoot <Qt path> -Test` (Rust only: `.\tools\check.ps1`) |
| Linux / macOS | `./qt-app/build.sh --test` (on macOS, pick Qt with `QMAKE=<Qt>/bin/qmake`) |

## 📏 Conventions

- **Rust**: `cargo fmt`; `cargo clippy --workspace --all-targets -- -D warnings` must be clean.
- **C++**: follow the repository's `.clang-format`.
- **Interface text**: add the English to `qt-app/translations/vellora_en.ts` and run `python tools/check_translations.py`. Keep it natural and short; abbreviate rather than change the layout.
- **Version**: leave it alone; the maintainer bumps it when releasing.

## 📬 Pull requests

1. Branch from `main`, one change per PR, with short English commit messages that say what changed.
2. Fill in the template's description and checklist.
3. The maintainer merges once every required check passes; PRs that only touch `.md` files skip the build and tests.

Contributions are licensed under the [MIT License](LICENSE); by taking part you agree to the [Code of Conduct](CODE_OF_CONDUCT.md).
