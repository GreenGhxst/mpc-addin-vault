# Testing HAKAI Vault

## Offline (GitHub Actions)

The `HAKAI Vault release` workflow runs:

1. `sh tools/build_armv7.sh build/package` — a Gen1 (armhf) `.so` in an `arm32v7/gcc:11-bullseye` container
   (glibc 2.31, so it loads on MPC OS 2.x and 3.x). It writes `mpc_vault_addin.so`, `addin.manifest` and
   `vault.conf` into the package folder.
2. `sh tools/build_aarch64.sh build/package-aarch64` — the Gen2 (aarch64) `.so` in an `arm64v8/gcc:12-bookworm`
   container (glibc 2.39 for MPC OS 3.x), with the same manifest and config.
3. `sh tools/test_host.sh` — the unit tests: config parsing and clamping, backup names, first copy, skipping an
   unchanged file, detecting a changed one, a different size in the same second, trimming to `keep`, never backing
   up non-`.xpj` files or its own vault folder, the Sample working copy (from `original_project_data.txt`), and
   safe project names. It prints `PASSED`.
4. `tools/release_addin.py` packages the addin zip(s) and `tools/catalog_check.py --catalog` checks them against the
   catalog rules. The zip(s) are attached to the **draft** release `vault-addin-v1.0.0`.

No `.so` has been loaded on an MPC yet; the tests cover the file logic, not MPC.

## Device checklist (to do — not yet run on hardware)

Install a draft release's zip on a matching device and record the result (device, MPC OS version, date) in `tested.json`
at the repository root and in the release notes.

1. **Install.** With SSH as root, in the unzipped folder: `sh install.sh` (it asks; `-y` skips the question, `-n`
   does not restart MPC). It should stop MPC once, add `/data/mpc-addins/vault/mpc_vault_addin.so` to MPC's
   `LD_PRELOAD`, back up `MPC.settings` and restart MPC. On HAKAI the installer should warn that
   `az01-launch-MPC` sets `LD_PRELOAD` itself (add the library there as `docs/ADDINS.md` says).
2. **Check it started.** `cat /data/mpc-addins/vault/vault.log` should end with `HAKAI Vault started (pid N)`. MPC should
   start normally (the addin starts a thread and returns).
3. **Save a project.** Save a project to `MPC Documents` (or your `folders=` folder). Within `interval` seconds
   `vault.log` should show `backed up ... -> .../HAKAI Vault/<name>/<timestamp>.xpj` (the `HAKAI Vault` folder in your
   MPC Documents folder), and the folder should show in MPC's browser (Files) and on the computer (SD/USB drive or
   FileBrowser addin).
4. **Change the project.** Add a track or a pad, save again. A second timestamped `.xpj` should appear; the first
   should stay. Save repeatedly (with `keep=2` to make it quick) and confirm only the newest two are kept.
5. **Confirm the copy is usable.** Copy one `HAKAI Vault/<name>/<timestamp>.xpj` back over the project's `.xpj` (or
   copy it to the project folder and open it from MPC's browser → Load Project). It should open as it was saved.
6. **MPC Sample.** Open a project, save it (check `original_project_data.txt` in `/data/TempProjects` names it and the
   folder it was saved in), make a change without saving and wait one interval: a backup of the working copy should
   appear in the saved folder's `HAKAI Vault/<name>/`. This is the autosave check.
7. **Off and uninstall.** Set `enabled=0` in `/data/mpc-addins/vault/vault.conf`, save it, make a change and save a
   project: no new backup should appear within one interval (no MPC restart). Remove with
   `sh /data/mpc-addins/vault/uninstall.sh` (typed `UNINSTALL` / `-y`); MPC should restart, the addin should be gone
   from `LD_PRELOAD`, and the most recent `vault.log` should stay in `/data/mpc-addins/vault/` only if you did not
   remove the folder (the uninstaller removes only the files it installed).
8. **No side effects.** With the addin installed, MPC's boot time should be unchanged, the screen/audio and the
   plugins should behave as before, and no DRM errors should appear (`journalctl` / `dmesg`).

Known limits: only `*.xpj` files are backed up; backups live in the `HAKAI Vault` folder inside the project's MPC
Documents folder (on the project's own drive); the working-copy check is the MPC Sample's `/data/TempProjects`
path; the addin only runs inside `/usr/bin/MPC` or `MPC Sample`.
