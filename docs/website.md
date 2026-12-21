# Website and repository presentation

The public product site is <https://masterhej.github.io/TodoBench/>. It is a static
GitHub Pages project site, built from `site/` using Python's standard library.
There is no framework, npm install, account service, analytics, external font,
or browser-side API dependency. Downloads and screenshot links work without
JavaScript; JavaScript adds theme previews and an accessible screenshot dialog.

## Build and preview

Install Python 3.10+ and an authenticated GitHub CLI, then run from the repository:

```bash
python3 scripts/build-site.py
python3 -m http.server 4173 --directory build/pages
```

Open <http://localhost:4173/>. The build resolves the latest **published stable**
release through GitHub, verifies every platform download against its actual asset
inventory, checks local links and documentation targets, and validates image
attributes, section anchors, and structured data. It writes only to `build/pages`.
Release version strings come from the published tag, which the native release
workflow derives from CMake. An unreleased CMake version never creates download
links to nonexistent binaries.

For a reproducible offline build, save an inventory once:

```bash
gh release view --repo masterhej/TodoBench --json tagName,isDraft,isPrerelease,url,assets > build/site-release.json
python3 scripts/build-site.py --release-data build/site-release.json
```

The deployed `release.json` records the exact inventory used. Check JavaScript
with `node --check site/app.js`; lint the workflow with `actionlint`.

## Publish

GitHub Pages is configured to use **GitHub Actions**. `.github/workflows/pages.yml`
validates pull requests, and deploys changes on `main` or a manual run. Publishing
an application release dispatches a site deployment from `main`, keeping the
GitHub Pages environment's branch restrictions intact instead of deploying from
the release tag. The build uses the new release's asset inventory.
When a release is published using the repository's automatic
`GITHUB_TOKEN`, GitHub may suppress a downstream release event; the release
workflow explicitly dispatches Pages after publication to cover that path.
A missing required asset fails the build and leaves the existing site in place.
Only `build/pages` is uploaded, never the whole repository or a workspace.

Update the README's versioned download table when publishing a new application
release. The site itself resolves released assets at build time. Keep all local
URLs relative so the `/TodoBench/` project prefix works correctly.

## Screenshots and branding

The site and README share original screenshots in `site/assets/screenshots/`.
`team.png`, `home.png`, and `everyday.png` are captured from the built-in sample
workspaces at 1280 × 820 using the native Nuski test harness. They use fictional
sample data and the Light theme in List view. The four theme images (`light.png`,
`dark.png`, `brown.png`, `paper.png`) show that same Team handbook sample so the
palette differences are directly comparable. They are real desktop app renders,
not HTML recreations. Native fonts can vary by platform.

Regenerate sample and theme captures from a current native build:

```bash
TODOBENCH_SCREENSHOT_DIR="$PWD/build/site-screenshots" \
build/dev/test_main_window team_workspace_visual_audit_and_screenshots
TODOBENCH_SCREENSHOT_DIR="$PWD/build/site-screenshots" \
build/dev/test_main_window sample_workflow_screenshots
```

Copy only the chosen screenshots into the site assets. Inspect new screenshots
before publishing; do not include personal workspaces. The social preview uses
the real Team project screenshot. The site logo is a copy of the app's existing
`packaging/icons/todobench.svg` master; keep it in sync if that master changes.
