<p align="center">
  <img src="docs/screenshots/banner.png" width="256" alt="3DS ThingSync">
</p>

<p align="center">
  <b>Keep your emulator saves in sync between your 3DS and your other devices, with Syncthing.</b>
</p>

<p align="center">
  <img alt="Version 0.9.0 beta" src="https://img.shields.io/badge/version-0.9.0%20beta-1c93c2">
  <img alt="Platform: Nintendo 3DS" src="https://img.shields.io/badge/platform-Nintendo%203DS-d12228">
  <img alt="License: GPLv3" src="https://img.shields.io/badge/license-GPLv3-8c8466">
</p>

<p align="center">
  <a href="../../releases/latest">Download</a> &nbsp;·&nbsp;
  <a href="#set-up-about-5-minutes">Set up</a> &nbsp;·&nbsp;
  <a href="#feedback-and-bug-reports">Report a bug</a> &nbsp;·&nbsp;
  <a href="#future-plans-and-ideas">Future plans</a> &nbsp;·&nbsp;
  <a href="CHANGELOG.md">Changelog</a>
</p>

3DS ThingSync is a [Syncthing](https://syncthing.net)-compatible sync app for a modded Nintendo 3DS. It keeps emulator saves (or any files) in sync between your 3DS and your other devices: a PC or Mac, a retro handheld running Syncthing (muOS, Batocera, ...), or a phone. Play on one, pick up on another. There's no cloud and no account: files go straight between your devices over your home Wi-Fi, encrypted, the way Syncthing always works.

<p align="center">
  <img src="docs/screenshots/3ds-main.png" width="32%" alt="The 3DS's top screen">
  <img src="docs/screenshots/3ds-qr-id.png" width="32%" alt="Press X: this 3DS's ID as a QR code, for phone Syncthing apps">
  <img src="docs/screenshots/3ds-qr.png" width="32%" alt="Press X again: the settings page as a QR code">
</p>

**Status: 0.9 beta.** It works well for its author's setup. Please report anything odd (see [Feedback](#feedback-and-bug-reports) below).

## Goals

In order of importance, borrowed from Syncthing's own:

1. **Never lose a save.** Old copies are kept, conflicts keep both versions, and a sync cut off half-way (Wi-Fi drop, battery dies) never leaves a broken file.
2. **Private.** Only devices you accept can connect, everything is encrypted, and nothing goes through anyone else's server.
3. **Easy.** Set up from a web page in about five minutes, with no typing on the 3DS.
4. **Automatic.** Once it's set up, open the app and it syncs.

## Features

- Talks real Syncthing (the BEP protocol over TLS 1.3), so your other devices just see another Syncthing device.
- **Several devices.** It syncs with each device in turn, and devices can find the 3DS and connect to it by themselves.
- **Set up from a web page.** While the app is open, go to **http://ThingSync.local** on your computer or phone. If that name doesn't work on your network, use the number address shown on the top screen, like `http://192.168.1.20:8080`, or press **X** twice and scan the QR code. On the page you can:
  - accept devices and folders;
  - browse the SD card;
  - pause and resume;
  - change folder types (send & receive, send only, receive only);
  - set ignore patterns and file versioning;
  - read the log.
- **Emulator extras:**
  - include filters (e.g. only `*.srm;*.sav`);
  - RetroArch ⇄ gpSP-3D save-state conversion;
  - an option that points gpSP-3D at the synced save folder.
- **Old files are kept, not lost.** When a file is replaced or deleted by a sync, the old copy is kept in `sdmc:/3ds/3ds-ThingSync/versions/` (simple, trash can or staggered versioning, or none). When two devices change the same file, both copies are kept, the Syncthing way (`.sync-conflict-…`).

## The web page

Everything is set up from a web page the 3DS serves while the app is open, on your computer or your phone:

<p align="center">
  <img src="docs/screenshots/web-page.png" width="640" alt="The settings page on a computer">
  <img src="docs/screenshots/web-page-phone.png" width="200" alt="The settings page on a phone">
</p>

## Install

You need a 3DS with custom firmware (Luma3DS) and the Homebrew Launcher.

**Quickest: scan the QR code** with [3dsDL](https://github.com/ankushKun/3dsDL) (or FBI: *Remote Install → Scan QR Code*). It downloads and installs the newest `.cia` straight onto the 3DS.

<p align="center">
  <img src="docs/qr-cia.svg" width="200" alt="QR code: download the newest 3DS-ThingSync.cia">
</p>

Or download the files from the [Releases](../../releases) page, then pick one:

- **HOME Menu icon:** copy `3DS-ThingSync.cia` to the SD card and install it with FBI.
- **Homebrew Launcher:** copy `3DS-ThingSync.3dsx` to `sdmc:/3ds/`.

### Updating

Install the new `.cia` over the old one (or replace the `.3dsx`). Your settings, devices and folders are kept in `sdmc:/3ds/3ds-ThingSync/`, so nothing needs setting up again.

## Set up (about 5 minutes)

1. **Start Syncthing** on your computer (or handheld) and make sure the 3DS is on the same Wi-Fi.
2. **Open 3DS ThingSync.** Its top screen shows this 3DS's device ID (press **X** for it as a QR code) and the web page address (**http://ThingSync.local**).
3. **Introduce the devices.** Pick one way:
   - **From the computer:** in Syncthing, click *Add Remote Device*. The 3DS usually shows up in its list of nearby devices; otherwise type the 3DS's ID. Within a minute, the 3DS's web page says the computer *wants to connect*. Click **Add Device** there.
   - **From a phone:** in the Syncthing app, add a device and scan the QR code on the 3DS's top screen (press **X**). Then, as above, click **Add Device** when the 3DS's web page says the phone *wants to connect*.
   - **From the 3DS:** press **SELECT** and pick your computer from the list. Then accept the 3DS in Syncthing on the computer.
4. **Share a folder.** In Syncthing on the computer, edit a folder → *Sharing* → tick the 3DS. On the 3DS's web page it appears as *wants to share*. Click **Add** and choose where it goes on the SD card (the *Browse* button helps).
5. **Done.** Files sync while the app is open. **A** syncs right away, and **START** or **HOME** closes the app.

**Tip:** set a password on the web page (*Settings*) so nobody else on your Wi-Fi can change what the 3DS shares.

## Good to know (beta limits)

- **Home Wi-Fi only.** No global discovery or relays yet, so it won't sync over the internet.
- **One device at a time.** It takes turns: it syncs one device, stays connected about 30 seconds for live changes, then moves to the next. A change made on device A reaches device B on B's next turn.
- **Syncs only while the app is open.** For overnight syncing, use **night mode**: leave the app open, put the 3DS on the charger and close the lid. The screens turn off and syncing carries on. (Real sleep mode stops all homebrew.)
- **Tested on a New 3DS.** An Old 3DS should work, but more slowly. Reports welcome.
- **Large folders:** the first sync of a big folder can take a while on the 3DS's Wi-Fi (roughly 0.5–1 MB/s).

## Future plans and ideas

Ideas, not promises, in no particular order. If one matters to you, say so in an [issue](../../issues): it helps decide what comes next.

**Syncing**
- **Away from home:** global discovery and relays, so the 3DS can sync over the internet like other Syncthing devices.
- **Several devices at once** instead of one after another.
- **Faster big transfers:** reuse unchanged parts of large files.
- **Syncing while asleep:** maybe possible with a system module that wakes the 3DS on a timer. Research says it could work, but nobody has tried it yet.

**Emulators**
- **Built-in save locations** for more 3DS emulators: PS1 (psx3ds memory cards), SNES (snes9x_3ds), GB/GBC and NDS.
- **"Which consoles do you play?"** setup on the web page: tick your consoles and the save folders set themselves up.
- **Save conversion** between emulators that store the same game's save differently (like the RetroArch ⇄ gpSP-3D save states today).

**Native ports**

Some games have a *native port* on the 3DS: the game rebuilt to run on the 3DS itself, not through an emulator, so it often runs better there. Elsewhere you'd still play the same game in an emulator. For example, *Crash Team Racing* in a PS1 emulator on your handheld or PC, and the CTR native port on your 3DS. The two keep their saves in different places and formats, so today your progress doesn't carry over between them.

- **Port save links:** link the port's save to the emulator's save, and the app moves and converts it each time it syncs. Race on the emulator, then pick up the same save in the port on your 3DS, and back again. Other candidates: *The Minish Cap* and *Metroid: Zero Mission* (GBA emulator ⇄ 3DS port).
- **A shared list of ports and their save locations.** This is an extra we're thinking about, and would build if enough people want it. Each port saves in its own place and its own way, so the app needs to know where and how for each one. Some ways that could work:
  - we collect a list of ports and their save paths, built into the app;
  - you add your own links on the web page, for ports that aren't on the list;
  - ports include a small file that tells the app where their save is and how to convert it, so new ports work without an app update.

  If you play ports and would use this, please say so in an [issue](../../issues), and mention which ports and where they keep their saves.
- **Game matching:** spot the same game on both sides by its ROM header and suggest the link.
- **Link any file by hand** from the web page.

**The app**
- **Colour themes.**
- **Keep the HOME button working:** for now, HOME closes the app, because suspending it froze the screen.
- **A synced homebrew folder:** send apps and ports to the 3DS from your computer.

## Feedback and bug reports

Please open an [issue](../../issues/new/choose). The best thing to attach is the **bug report file**:
1. While the app is open, go to its web page (the address on the 3DS's top screen).
2. In the **Log** section, click **Download bug report**.
3. Attach the downloaded `3DS-ThingSync-report.txt` to your issue.

It has the app version, your settings (without the password) and the logs. If the app crashed and the page won't open, attach the newest file from `sdmc:/3ds/3ds-ThingSync/logs/` instead. When it starts after a crash, the app tells you so, and keeps that log.

Found a security problem (for example, a way for someone else on the Wi-Fi to change or read files)? Please don't post it in a public issue: use **Report a vulnerability** on the repository's *Security* tab instead.

## Building from source

You need [devkitPro](https://devkitpro.org) (devkitARM + libctru) and Python 3.

```bash
tools/get-wolfssl.sh      # downloads wolfSSL 5.9.4 into third_party/
make 3ds                  # build/3ds/3DS-ThingSync.3dsx
make -f Makefile.3ds cia  # build/3ds/3DS-ThingSync.cia (needs tools/makerom from Project_CTR
                          # and tools/bannertool from github.com/carstene1ns/3ds-bannertool)
make && make test         # the Mac/Linux test build and its tests (needs Syncthing installed)
```

## Credits and licence

- The Syncthing protocol and project: [syncthing.net](https://syncthing.net). 3DS ThingSync is an independent app; it isn't made by or affiliated with the Syncthing project.
- TLS and crypto: [wolfSSL](https://www.wolfssl.com) (GPLv3).
- QR codes: [QR Code generator library](https://github.com/nayuki/QR-Code-generator) by Project Nayuki (MIT).
- The 3DS toolchain: [devkitPro](https://devkitpro.org) / libctru. CIA building: [makerom](https://github.com/3DSGuy/Project_CTR) and [bannertool](https://github.com/carstene1ns/3ds-bannertool).

Licensed under the **GNU GPL v3** (see `LICENSE`).
