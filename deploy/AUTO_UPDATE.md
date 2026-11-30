# Auto-update

The mod (`src/mod/updater.cpp`) and the launcher (`launcher/Updater.cs`) update themselves from a
signed manifest on the CDMP site. They are on by default. `[update] auto=0` in `cdmp.ini`, or
unticking "Update automatically" in the launcher, turns them off.

## What is served

| URL | What |
|---|---|
| `https://cdmp.breakneckhosting.com/update/manifest.txt` | the manifest, `Cache-Control: no-store` (clients also add `?t=`) |
| `.../update/manifest.txt.sig` | base64 of the raw 64-byte r‖s ECDSA P-256 / SHA-256 signature of the exact manifest bytes |
| `.../update/files/<name>` | the binaries, at versioned names, never overwritten |

On disk: `C:\wwwroot\cdmp\update\`. nginx: `deploy/cdmp.conf` (`location ~ ^/update/manifest...`).

```
cdmp-update 1
mod <a.b.c> <game PE timestamp, 8 uppercase hex> <sha256> <size> <https url>   one per game build
launcher <a.b.c> <sha256> <size> <https url>
notice <info|warn> <text to the end of the line>                at most one: the launcher's banner
status <game PE timestamp> <ok|off> <text to the end of the line>   one per game build
```

Clients ignore line kinds they don't know. A malformed `mod` or `launcher` line rejects the whole
manifest. A malformed `notice` or `status` line is only skipped. Their text is printable ASCII, at
most 300 characters. Clients from before these lines skip them as unknown kinds, so adding them never
breaks an update.

- `notice`: the launcher shows it as a banner at the top (`warn` in amber). The mod logs it.
- `status ... off`: co-op is known not to work on that game build (say, right after a game patch).
  The launcher shows the text under the game folder and asks before Start. The mod logs a WRN line.

## Key

- **Private key:** `C:\cdmp_update_key\update_key.pem`, readable by Administrators and SYSTEM only.
  Never copy it anywhere else. If it leaks, make a new key and ship clients with the new public key;
  old clients then stop updating.
- **Public key (raw X‖Y):** `src/common/update_key.h` and `launcher/UpdateKey.cs`, also in
  `C:\cdmp_update_key\update_key.pub.hex`.

## Publishing

```
cd tools\update
py -3.12 -I publish_update.py --asi ..\..\build\bin\Release\cdmp.asi --mod-version 0.4.6 --game-pe 6B07E5E9
py -3.12 -I publish_update.py --launcher ..\..\dist\launcher-0.6.4\CDMP-Launcher.exe --launcher-version 0.6.4
py -3.12 -I publish_update.py --remove-mod 6B07E5E9      # stop offering that build's mod
py -3.12 -I publish_update.py --notice warn "Game patch out: co-op is off until the mod catches up."
py -3.12 -I publish_update.py --clear-notice
py -3.12 -I publish_update.py --status 6B07E5E9 off "Broken by today's game patch, fix coming."
py -3.12 -I publish_update.py --clear-status 6B07E5E9
add --dry-run to see the new manifest first
```

The script:

1. copies the file to its versioned name;
2. keeps the other game builds' lines;
3. signs, then checks the signature and the files on disk;
4. fetches the manifest, signature and files back through Cloudflare and compares the bytes.

Rules:

- **Versions:** `--mod-version` must match the version resource built into the asi (CMake
  `PROJECT_VERSION`, `cmake/cdmp_version.rc.in`). The launcher refuses a mod whose resource differs.
  It also refuses a launcher exe whose file version differs from the manifest (this prevents a restart
  loop).
- **Sign first:** sign the binaries first (`C:\simlink\tools\sign.py`), then publish them. A signed
  file has different bytes, so publishing an unsigned one under a version name that should be signed
  means bumping the version.
- **Test:** `py -3.12 -I test_publish_update.py`. `tools/update/test_vector.txt` is a manifest signed
  with a test key that the launcher tests verify, which keeps the two formats in line.
- **Live check:** `dotnet run --project launcher.tests -c Release -- --live-manifest` verifies the
  real manifest with the real key.

## Launcher behaviour

- **On open:** it fetches and verifies the manifest in the background. With updates off it still
  reads the manifest for the notice and the game build's status, and downloads nothing.
- **Newer launcher:** it downloads the exe and checks size and SHA-256. It writes `<exe>.new` and
  checks that file's own version, renames the running exe to `<exe>.old` and `.new` to the exe, then
  restarts. If Start was already pressed it waits until next time instead. `.old` is deleted on the
  next start. A `dotnet build` (framework-dependent) launcher never replaces itself.
- **Newer mod for the installed game build:** if it is newer than both the installed mod and the one
  the launcher carries, it is downloaded and checked, and Start installs it.
- **Never a downgrade:** a newer installed `cdmp.asi` counts as installed, and neither the launcher's
  own copy nor an older download is written over it.
