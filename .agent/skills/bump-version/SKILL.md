---
name: bump-version
description: >-
  Bumps VChar64 project versions, writes user-facing CHANGELOG release notes in
  Simplified Technical English (ASD-STE100), and updates AUTHORS for external
  contributors. Use when the user asks to bump the version or prepare a release
  (for example, /bump-version v1.2.0). Don't use for git commits or tags unless
  explicitly requested.
---

# Bump Version Skill

## 1. Verify the New Version

Check that the user provided a valid semantic version (strip any leading `v`,
such as `v1.2.0` -> `1.2.0`). `CMakeLists.txt` requires a strict numeric
`MAJOR.MINOR.PATCH` version for `project(vchar64 VERSION ...)` and
`QVersionNumber`. If the user omitted the version or gave a non-numeric format,
ask for clarification first.

## 2. Update Project Version, About Dialog & Copyright Files

Update the version string and copyright year in the project files:

- `CMakeLists.txt`:
  - Update `project(vchar64 VERSION x.y.z LANGUAGES CXX)`. This propagates
    `VCHAR64_VERSION` to the GUI app, **About** dialog (`src/aboutdialog.cpp`),
    `vchar64-cli`, Auto Updater, and exported file headers.
- `src/aboutdialog.cpp` (**About** dialog):
  - Check that `AboutDialog` displays `VCHAR64_VERSION` (not a hardcoded old
    version string) and update the copyright year (for example,
    `Copyright 2015–YYYY`) to match the release year.
  - Check that links in the About dialog (such as `AUTHORS` and project URL)
    remain current.
- `src/res/Info.plist`:
  - Update `CFBundleShortVersionString` and `CFBundleVersion` to `x.y.z`.
  - Update `CFBundleGetInfoString` and `NSHumanReadableCopyright` to the
    release year (`Copyright 2015–YYYY Ricardo Quesada`).
- `mkdocs.yml`:
  - Update the end year in `copyright:` if the release year changed.

## 3. Review Recent Changes & Track Feature Lifecycle

List all commits since the previous release tag in chronological order so you
can trace when each feature first appeared:

```bash
git log --reverse $(git describe --tags --abbrev=0)..HEAD --format='=== %h %aN <%aE> %s ===%n%b'
```

Track every feature across the release cycle before drafting `CHANGELOG`:

1. **List new features added in this cycle**: Record each feature introduced
   after the previous release tag (for example, Bitmap modes, Shared Charset
   Banks, or Room Grid).
2. **Classify every fix against the previous release**:
   - **Fixed bug existed in the previous release tag**: Keep it as a `[FIX]`
     entry.
   - **Fixed bug belongs to a feature added in this same cycle**: Do **not**
     list it as a `[FIX]` entry. Users never shipped the unreleased code, so
     mentioning fixes to brand-new features adds noise. Fold any extra
     capability into the feature's `[NEW]` bullet instead.
   - *Example*: If `Bitmap` mode was added during the `v2.0.0` cycle and two
     later commits fixed Bitmap palette and export bugs in the same cycle, list
     only the `[NEW]` Bitmap mode entry and omit both `[FIX]` items.
3. **Group by user impact**: Consolidate related commits into clear
   user-facing bullets rather than writing one bullet per commit.

## 4. Update CHANGELOG (User-Facing "What" + ASD-STE100)

Insert a new release section at the top of `CHANGELOG` above the previous
release header, separated by a blank line:

```text
x.y.z (DD Month YYYY)
* [NEW] ...
* [FIX] ...
* [BREAKING] ...
* [INFO] ...
```

Use the current date in `DD Month YYYY` format (for example,
`14 December 2026`). `docs/changelog.md` includes `CHANGELOG` directly for
MkDocs, so updating `CHANGELOG` updates the documentation site too.

Apply the `asd-ste100` skill (when available) and enforce both rules below:

1. **Focus on "What", Not "How"**: `CHANGELOG` serves users of VChar64, not
   maintainers who read `git log`. State user-visible capabilities, supported
   file formats, assemblers, export targets, UI behavior, keyboard shortcuts,
   CLI options, and fixed symptoms. Omit internal C++ class names, Qt widget or
   slot names, file paths, and implementation mechanics.
2. **Use ASD-STE100 Simplified Technical English**:
   - Start entries with active imperative verbs (`Support`, `Add`, `Export`,
     `Fix`, `Keep`, `Remove`).
   - Keep sentences short (`<= 20` words for actions, `<= 25` words for
     descriptions), with one main idea per sentence.
   - Use simple tenses only. Avoid `-ing` participles, passive voice, phrasal
     verbs (`fall back`, `spin up`), prose semicolons, and filler adjectives
     (`comprehensive`, `seamless`, `robust`).

### Example

- **Avoid ("how" + internal symbols)**:
  `* [NEW] Add EntityEditorDialog and MapWidget entity placement mode with State v6 binary chunk serialization.`
- **Prefer ("what" + ASD-STE100)**:
  `* [NEW] Place entities and trigger zones on maps (press N) and export entity tables to RAW, PRG, ASM, or C.`

## 5. Update AUTHORS (External Contributors)

Check all commit authors and `Co-authored-by:` trailers since the previous
release tag:

```bash
git log $(git describe --tags --abbrev=0)..HEAD --format='%aN <%aE>' | sort -u
git log $(git describe --tags --abbrev=0)..HEAD --format='%(trailers:key=Co-authored-by,valueonly)' | sort -u
```

- Ignore the main author (**Ricardo Quesada**, across any email address such as
  `ricardoquesada@gmail.com` or `ricardoq@google.com`) and automated bots.
- If no other human contributors committed since the previous tag, leave
  `AUTHORS` unchanged.
- If external contributors exist, add any new contributors (or new major
  contributions for existing ones) under `Contributors:` in `AUTHORS`, matching
  the existing format:

```text
Contributor Name:
    - Brief summary of contribution
```

## 6. Verify and Notify User

1. Check that `CMakeLists.txt`, `src/aboutdialog.cpp`, `src/res/Info.plist`,
   and `mkdocs.yml` match the new version and current release year with no
   stale version or copyright strings. (AutoUpdater reads the published GitHub
   Release directly, so no separate version manifest file is needed.)
2. Check that `CHANGELOG` contains no `[FIX]` entries for features introduced
   in this same release cycle, and check `AUTHORS` when external contributors
   exist.
3. Rebuild and run the headless unit test suite to verify the version bump
   builds cleanly and passes all tests:

   ```bash
   ./tools/cmake_run_tests.sh
   ```

4. Summarize the updated files, and do not commit or tag unless asked.
