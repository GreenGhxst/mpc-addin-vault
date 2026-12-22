# HAKAI Vault

An `LD_PRELOAD` addin for Akai MPC OS standalone devices that keeps **versioned backups of your MPC projects**.
Every time a project file changes, a copy is kept in a `HAKAI Vault` folder beside it; older versions are trimmed
automatically. On the MPC Sample it also backs up the open project's working copy, so unsaved work has a snapshot.

> **Status:** first release. Built and unit-tested offline in GitHub Actions; **not yet run on a device**. The
> device checklist is in [docs/TESTING.md](docs/TESTING.md). Do not publish the draft release until a device test is
> recorded.

It uses the shared addin installer and release tooling from [mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins)
(`docs/ADDINS.md`). No kernel, root filesystem or MPC binary changes.

## What it does

- **Looks where your projects are.** By default it scans MPC's project folders:
  `/sdcard/MPC Documents`, `/sdcard/Force Documents`, the internal/external-SD `MPC Documents` folders and every
  `/media/<volume>/MPC Documents` and `/media/<volume>/Force Documents` (subfolders too, but never symlinks and
  never its own backup folders). Extra folders can be listed in `vault.conf` (`folders=/path:/another`).
- **Backs up every saved project.** A project is `*.xpj`. When its size or mtime changes, it is copied into
  `<MPC Documents folder>/HAKAI Vault/<project name>/YYYYMMDD-HHMMSS.xpj` (the save time), even when the
  project is in a subfolder. The newest `keep` versions are kept (default 30), and only files that follow that
  timestamp name are ever removed.
- **The MPC Sample's working copy.** On the Sample the open project is `/data/TempProjects/Temp-Project.xpj`, with
  `original_project_data.txt` beside it naming the project and the folder it was saved in. That working copy is copied to
  the saved folder's `HAKAI Vault/<project name>/` (or `/data/TempProjects/HAKAI Vault/Working Project/` when it has
  not been saved yet), so a crash or a mistaken reload does not lose the session's work.
- **Never half-copies a save.** The size and mtime are taken before and after the copy; a file that changed during it
  is tried again next scan. Files are copied to a temporary name and renamed into place.
- **Never in the way.** The worker runs in its own thread inside MPC, has no hooks, never touches audio and never opens
  the display; the constructor starts it and returns. It only does anything in the MPC process itself.
- **Settings and log.** `vault.conf` sits in the addin's own folder and is read again on every scan (`enabled=0` stops
  it; `interval`, `keep`, `scan_media`, `temp` and `folders` are in [etc/vault.conf.example](etc/vault.conf.example)).
  Its log is `vault.log` in the same folder (rotated at 256 KB).

## Install

Use a release zip from this repository's Releases page (it carries `install.sh` and `INSTALL.md`). Copy it to the device
(or unzip it there) and, as root (SSH) or from the desktop installer app, run:

```sh
sh install.sh          # stops MPC once, adds the addin and restarts it; -y doesn't ask, -n does not restart
sh /data/mpc-addins/vault/uninstall.sh   # later, to remove it
```

It installs into `/data/mpc-addins/vault/`, adds its library to MPC's `LD_PRELOAD` through the shared addin installer
(other addins stay), and keeps your `vault.conf` when you upgrade. Backups are written next to your projects in
`HAKAI Vault` folders, so they show up in MPC's browser and your computer, and can be copied back over a project with
any file manager (or the `filebrowser` addin). Set `enabled=0` in `vault.conf` for a quick off switch without
uninstalling; restart-free.

## Build and test

```sh
sh tools/test_host.sh       # x86 unit tests (config, naming, copying, retention, the Sample working copy)
sh tools/build_armv7.sh     # Docker with arm/v7 -> build/package/mpc_vault_addin.so (Gen1, glibc 2.31)
sh tools/build_aarch64.sh   # Docker with arm64 -> build/package-aarch64/mpc_vault_addin.so (Gen2)
```

CI (`.github/workflows/release.yml`) builds both architectures, runs the unit tests, packages the zip(s) with
`release_addin.py` and attaches them to the draft release `vault-addin-v1.0.0`; it refuses a published tag (bump the
version input on a workflow run).

## Limits

- Project files are read as opaque copies: `.xpj` files are backed up as they are; no project content is parsed.
- A `.xpj` saved in a subfolder shares its project name's backup folder with a same-named project at the root; it is
  only backed up when its own size or mtime changes.
- Backups live on the same drive as the project (`<project folder>/HAKAI Vault`); copy them elsewhere for off-device copies.
- The working-copy backup only covers the MPC Sample's `/data/TempProjects/Temp-Project.xpj`; other models' unsaved projects
  are not covered.
- It does nothing in processes other than `/usr/bin/MPC` or the Sample's `MPC Sample`.
- The addin must be loaded by the shared installer's `LD_PRELOAD` setup; on HAKAI, `/usr/bin/az01-launch-MPC` sets
  `LD_PRELOAD` itself, so the installer warns (the same limit as other addins; see `docs/ADDINS.md`).

## License

MIT — see [LICENSE](LICENSE). HAKAI Vault is an independent community project; it is not affiliated with, endorsed by or
officially supported by Akai Professional or inMusic Brands. MPC, Akai and Force are trademarks of their respective owners.
