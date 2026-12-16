# What's new (更新内容) notes

The card Vellora shows once after an update reads its notes from this folder.
One file per release that has something to tell; a release without a file shows
no card after the update (Settings > About still opens the newest notes not
newer than the running version).

To add a release:

1. Add `<version>.json` here, the version exactly as the app reports it
   (`vellora.pro` VERSION / `main.cpp`), e.g. `0.6.0.json`. Copy an existing
   file for the shape:

   ```json
   {
     "zh": {
       "title": "一句话标题",
       "items": [{"title": "功能名", "description": "一行说明。"}],
       "extra": "另外：可选的一行小改动。"
     },
     "en": {
       "title": "One-line title",
       "items": [{"title": "Feature", "description": "One short line."}],
       "extra": "Also: an optional line of smaller changes."
     }
   }
   ```

   `zh` and `en` both need `title` and the same number of `items`, each with
   `title` and `description`; `extra` is optional (leave it out for none).
   Keep each description to one short line.
2. List it in `qt-app/resources.qrc` next to the others:
   `<file>whats-new/<version>.json</file>`.
3. Run `python -m pytest installer/tests/test_release_policy.py`; it checks
   every file here.

The eyebrow ("Vellora <version> 更新内容"), the buttons and the release-notes
link (`https://github.com/mirad-tech/vellora/releases/tag/v<version>`) are
generic UI text in `whats_new.cpp` and need nothing per release.
