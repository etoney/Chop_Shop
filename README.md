# Cutthroat

A hard & soft clipper plugin (VST3 / AU) by **Castle Danger Music Company**.

- **Modes:** MASTER (transparent) and AGGRESSIVE (drums & tracks)
- **Color:** a dial that adds harmonic saturation to either mode (0 = none, 100 = full)
- **Clip shape:** HARD or SOFT in both modes
- **Extras:** oversampling (off / 2x / 4x / 8x, latency reported to the host), MIX for parallel clipping, GAIN MATCH, SCRAPS (listen to just what's chopped off), live transfer-curve display, IN / CHOP / OUT meters, factory + user presets

See `controls.txt` for every control and `readme.txt` for installing.

## Building

Pushing to `main` runs GitHub Actions, which builds macOS (VST3 + AU, universal) and Windows (VST3), then:

- uploads the builds as workflow artifacts, and
- pushes the release zips to the `downloads-macos` / `downloads-windows` branches.

A Linux job runs the headless checks (`test/snapshot.cpp`): DSP tests (ceiling, transparency, COLOR in both modes, SCRAPS, latency, presets) and renders the editor to PNGs, uploaded as the `gui-snapshots` artifact.

Local build:

```
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --target Cutthroat_VST3
```

Built with JUCE 8.0.15 (same as Torment, Possessed and Dead Air).

## Update checker

When the plugin window opens, the plugin checks <https://castledangermusic.com/wp-content/uploads/cdm/plugin-versions.json> on a background thread (at most once a day, shared by every Castle Danger plugin on the computer). If that file lists a newer version for this plugin, a small **UPDATE** lamp appears on the Castle Danger plate; clicking it opens the download page on castledangermusic.com. The plugin never downloads or installs anything, and stays silent when offline. The code is `Source/CDUpdate.h`, identical in every Castle Danger plugin.

**Releasing:** after a new build is downloadable on the site, raise this plugin's `version` in `wp-content/uploads/cdm/plugin-versions.json` on the site (CD Connect `write_file`). Don't raise it before the download is live, or users will be sent to the old build.

To turn the check off on a machine, create an empty file named `no-update-check` in `~/Library/Application Support/Castle Danger/` (macOS) or `%APPDATA%\Castle Danger\` (Windows).
