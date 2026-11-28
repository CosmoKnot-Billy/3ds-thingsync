# Changelog

## 0.9.0 beta

First public release.

- Syncthing-compatible sync over home Wi-Fi (BEP over TLS 1.3).
- Several devices: takes turns between them; devices find the 3DS on the LAN (local discovery) and can connect to it.
- Unknown devices that connect show up on the web page as "wants to connect"; shared folders as "wants to share".
- Web page on the 3DS for all settings: devices, folders, folder types, pause/resume, ignore patterns, file versioning (none, trash can, simple, staggered), rescan interval, password, SD card browser, log.
- Emulator extras: include filters, RetroArch <-> gpSP-3D save-state conversion, gpSP-3D save folder link.
- Night mode: close the lid and the screens turn off while syncing goes on (on by default; Settings on the web page).
- Safety: like Syncthing, every synced folder gets a hidden `.stfolder` marker; a folder that was moved, renamed or deleted isn't synced (so other devices don't delete their copies). The web page only answers to IP addresses, `.local` names and localhost.
- Conflicts kept as `.sync-conflict-…` copies; replaced files kept in versions/.
- Skips macOS/Windows clutter (`._*`, `.DS_Store`, `Thumbs.db`, ...).
- The web page answers at http://ThingSync.local (mDNS; also on port 80), and X shows a QR code of the page address.
- QR code of the 3DS's ID (on first start, and anytime with X) for phone Syncthing apps.
- Graphical top screen with the spinning logo (3D slider supported); the bottom screen shows the log.
- HOME Menu install (.cia, with banner and sound) or Homebrew Launcher (.3dsx).
- "Download bug report" on the web page; the app notices when its last run didn't end normally.
- The web page keeps answering while the 3DS scans or transfers.
