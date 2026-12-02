# brisneylander/gaggimate fork

Personal fork of [jniebuhr/gaggimate](https://github.com/jniebuhr/gaggimate) for a
Rancilio Silvia with a GaggiMate Pro. Its purpose is to build and install my own
firmware over Wi-Fi while staying in sync with upstream.

## What's different from upstream

| File                                               | Change                                                                                                                                                                                                                                                                                                                                                |
| -------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `src/display/plugins/WebUIPlugin.h`                | `RELEASE_URL` points at this fork's releases, so OTA updates come from here.                                                                                                                                                                                                                                                                          |
| `.github/workflows/fork-release.yml`               | Fork-only copy of `build.yml`: builds the firmware on `v*-lasimona*` tags and publishes a GitHub release here. It leaves out the steps that upload to the official update server.                                                                                                                                                                     |
| `.github/workflows/fork-nightly.yml`               | Switched off: the fork publishes no Nightly builds (Actions limit for forks), so use the Stable channel. Kept for a one-off test build: **Actions → Fork Nightly → Enable workflow**, then **Run workflow**.                                                                                                                                          |
| `.github/workflows/check.yml`, `ota-testbench.yml` | Upstream's files with narrower triggers: branch pushes and PRs that touch the code each one checks (no tag runs), to stay under GitHub's Actions limit for forks. GitHub switched Actions off on the fork for usage on 2026-11-25. Fork Release still runs the OTA test bench on every release. Keep the triggers when merging upstream.              |
| `site/`, `.github/workflows/fork-pages.yml`        | The fork's front page, published to GitHub Pages at https://brisneylander.github.io/gaggimate/ on pushes that change it.                                                                                                                                                                                                                              |
| Boiler control                                     | Lag compensation, flush to target (after steaming, change to Brew and double-tap Start), tank estimate, heater safety layer, machine profiles and the Tune this machine routine: goal, bench observations and how the code addresses them in [docs/boiler-control.md](docs/boiler-control.md); bench data and open items in [ROADMAP.md](ROADMAP.md). |
| `src/display/models/pressure_exit.h`               | Profile phases that end on "pressure ≥ X" ignore pressure trapped in the boiler from the last shot (logged at 1–7 bar), which used to end a first "fill until 2.5 bar" phase at once and skip the preinfusion. The target counts once the pressure has been below it since the shot started.                                                          |
| `scripts/flash.py`                                 | First install of this fork on a machine over USB: downloads a release and flashes the display and controller with esptool. See [Installing on a machine](#installing-on-a-machine).                                                                                                                                                                   |
| `FORK.md`                                          | This file.                                                                                                                                                                                                                                                                                                                                            |

Upstream's own `Build`, `Build Nightly` and `Deploy PR Preview` workflows are
**disabled** in this fork's Actions settings, because they need upstream's secrets.

## Installing on a machine

> **At your own risk.** This fork is unofficial, experimental firmware, provided as is with no warranty of any kind.
> Installing and using it is entirely at your own risk: I take no responsibility for any damage to your machine, your
> GaggiMate boards or anything else, for injury, or for any other loss that results. Espresso machines run on mains
> electricity and get very hot; always unplug the machine before opening it or connecting anything inside it.

A machine running official GaggiMate only takes Wi-Fi updates from upstream, so the first install of this fork is over
USB.

The easiest way is the [web installer](https://brisneylander.github.io/gaggimate/flash.html) (`site/flash.html`) in
Chrome or Edge: ESP Web Tools, like GaggiMate's own flasher, with the latest release's files copied in by
`fork-pages.yml` after each release. Its recommended display option writes only the firmware (plus `boot_app0.bin` to
reset `otadata`), so settings, profiles and shot history stay; the controller then updates over Wi-Fi from the display.

From the command line, `scripts/flash.py` does a full install of both boards. Export profiles first: flashing the
display replaces its filesystem.

After the setup wizard, choose the Silvia profile in the configuration screen: **Settings → Machine → Machine Boiler
Profile → Rancilio Silvia 230 V**, then save. The wizard's own **Rancilio Silvia** choice is upstream's basic preset
and leaves this fork's boiler control switched off.

```sh
pip install esptool
python3 scripts/flash.py            # latest La Simona release: display, then the controller
python3 scripts/flash.py --nightly  # the nightly pre-release instead (only when a test build is up)
```

Without a checkout, save
[`flash.py`](https://raw.githubusercontent.com/brisneylander/gaggimate/la-simona/scripts/flash.py) on its own; it only
needs Python and esptool. It downloads the release's `.bin` files, reads each board's flash layout from its
`partitions.bin`, blanks `otadata` (so a board that last booted its second app slot after an OTA update starts the new
firmware) and runs esptool, pausing for you to swap the USB cable from the display to the controller. Other options:
name the boards (`display`, `headless`, `controller`), `--tag v1.9.0-lasimona009`, `--port COM3`, `--dir <folder>` for
files already downloaded and `--dry-run` to print the esptool commands. If a board won't connect, hold BOOT while
plugging it in.

After that, pick **Stable** under **Settings → System & Updates** and updates arrive over Wi-Fi.

## Releasing a build

Releases are called **La Simona N**, tagged `v<upstream release>-lasimonaNNN`, on the `la-simona` branch: upstream
GaggiMate plus this fork's changes. (Before 2026-11-01 they were Thermal Tune 1–36, tagged `simonNNN` and
`thermaltuneNNN`; that history is in the `thermal-tune` branch.)

1. Make the change on `la-simona` and push.
2. Tag it and push the tag:
   ```sh
   git tag v1.9.0-lasimona002
   git push fork v1.9.0-lasimona002
   ```
3. The **Fork Release** workflow builds everything (about 10–15 min) and publishes the release. Set its title to
   **La Simona 2**. If GitHub misses the tag push: `gh workflow run "Fork Release" --ref v1.9.0-lasimona002`.
4. On the machine: **Settings → System & Updates**, channel **Stable**, then _Update Controller_
   and _Update Display_. The display checks for updates every 30 min, or straight away
   after _Save Channel & Refresh_.

**Stable** installs this fork's tagged releases; use it. **Nightly** installs whatever the `nightly` pre-release holds,
and the fork no longer publishes nightly builds: the **Fork Nightly** workflow (`.github/workflows/fork-nightly.yml`)
is switched off, because building on every push tripped GitHub's Actions limit for forks (2026-10-30) and Actions were
switched off on the fork for usage on 2026-11-25. The `nightly` pre-release is only ever a one-off test build (enable
the workflow and run it by hand). A head build reports e.g.
`v1.9.0-lasimona001-3-g6bb7704`, newer than lasimona001 and older than lasimona002, so going back to Stable picks up
the next release. **Upstream** installs the official GaggiMate release, even an older one (see below).

## Version numbering

The OTA code (`lib/OTA/src/common.cpp` → `update_required`) installs a release only if its
version is **strictly greater** than what's running (the Upstream channel excepted). Its semver library treats a
suffixed version as **newer** than the plain one (`1.9.0-lasimona001 > 1.9.0`), compares suffixes letter by
letter with runs of digits compared as numbers, and only reads the part up to the first `.` after the patch number.
For a Stable update it takes the version from the **release's tag name**, not from the firmware file.

So tag builds as **`v<upstream release the code is based on>-lasimona<3 digits>`**:

- `v1.9.0-lasimona001`, `v1.9.0-lasimona002`, … each installs over the previous one.
- Don't put a dot in the suffix (`-lasimona.2`). Everything after the dot is ignored.
- When upstream releases a new version (e.g. `v1.9.1`), sync the fork and continue at `v1.9.1-lasimona<next number>`.
- **Changing the suffix name:** a machine only takes the new name if it sorts after the old one letter by letter.
  When it doesn't (on 2026-11-01 the machine ran `v1.9.0-vanilla`, and l < v), publish the first build once more under
  a temporary tag that does sort after the old name (`v1.9.0-wtransition`), marked latest. The machine installs it and
  then reports the firmware's real version; delete the temporary release straight after, or it keeps being offered.

## Staying in sync with upstream

On GitHub, use **Sync fork → Update branch** on this repo's front page. That brings in
upstream `master` (= official nightly). The changes here are small, so merges should
normally be clean. After syncing, tag a new `-lasimonaNNN` build to install it.

## Going back to official firmware

- **Over Wi-Fi:** choose the **Upstream** update channel under Settings → System & Updates, save, then update the
  controller and the display. It installs upstream's latest release even when its version is lower, and from then on
  the machine follows upstream's releases. Coming back to this fork afterwards needs a USB flash.
- **Over USB (always works):** flash upstream's release `.bin` files (bootloader, partitions,
  firmware and filesystem for both the display and the controller board) with esptool or
  the official web flasher. Export profiles first. `scripts/flash.py --dir <folder>` flashes upstream's files too, once
  they're downloaded into one folder.

## Licence

GaggiMate is licensed CC BY-NC-SA 4.0, and this fork is too. It's for personal, non-commercial use.

## Private standby logo

The fork's standby logo is not in this repository. The release workflow (`fork-release.yml`) decodes the
`STANDBY_LOGO_C_GZ_B64` Actions secret into `src/display/ui/default/eez/images/ui_image_logo.c` before building, and
marks the file `skip-worktree` so the firmware version stays clean. Without the secret the stock logo is built.

To change it: generate the 392x53 `LV_IMG_CF_ALPHA_8BIT` `ui_image_logo.c`, then
`gzip -9 -c ui_image_logo.c | base64 -w0 | gh secret set STANDBY_LOGO_C_GZ_B64 -R brisneylander/gaggimate` and tag a
release. Never commit the generated file or its PNG sources. The firmware binaries attached to releases are public and
contain the image.
