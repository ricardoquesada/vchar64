---
name: bump-version
description: >-
  Bumps VChar64 project versions and writes user-facing CHANGELOG release notes
  in Simplified Technical English (ASD-STE100). Use when the user asks to bump
  the version or prepare a release (for example, /bump-version v1.2.0). Don't
  use for git commits or tags unless explicitly requested.
---

# Bump Version Skill

## 1. Verify the New Version

Check that the user provided a valid semantic version (strip any leading `v`,
such as `v1.2.0` -> `1.2.0`). `CMakeLists.txt` requires a strict numeric
`MAJOR.MINOR.PATCH` version for `project(vchar64 VERSION ...)` and
`QVersionNumber`. If the user omitted the version or gave a non-numeric format,
ask for clarification first.

## 2. Update Project Version Files

Update the version string in the project manifests:

- `CMakeLists.txt`:
  - Update `project(vchar64 VERSION x.y.z LANGUAGES CXX)`. This propagates
    `VCHAR64_VERSION` to the GUI app, `vchar64-cli`, About dialog, Auto Updater,
    and exported file headers.
- `src/res/Info.plist`:
  - Update `CFBundleShortVersionString` and `CFBundleVersion` to `x.y.z`.

## 3. Review Recent Changes

List all commits since the previous release tag:

```bash
git log $(git describe --tags --abbrev=0)..HEAD --format='=== %h %s ===%n%b'
```

Group the changes by user impact rather than one bullet per commit. Omit fixes
for bugs introduced in the same unreleased cycle.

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

## 5. Update LATEST_VERSION.txt (Stable Releases Only)

For stable releases, update `LATEST_VERSION.txt` (read by the HTTPS Auto
Updater):

- Update `stable_version: x.y.z`.
- Update `stable_url: https://github.com/ricardoquesada/vchar64/releases/tag/vx.y.z`.
- Update the `changes:` `<ul>...</ul>` list with concise user-facing highlights
  from `CHANGELOG` (the updater converts `<li>` items to plain-text bullets).

Do not update `LATEST_VERSION.txt` for pre-releases or unreleased development
bumps unless the user explicitly asks.

## 6. Verify and Notify User

1. Verify that `CMakeLists.txt` and `src/res/Info.plist` (and
   `LATEST_VERSION.txt`, if updated) match the new version and contain no stale
   previous version strings.
2. Rebuild and run the headless unit test suite to verify the version bump
   builds cleanly and passes all tests:

   ```bash
   ./tools/cmake_run_tests.sh
   ```

3. Summarize the updated files, and do not commit or tag unless asked.
