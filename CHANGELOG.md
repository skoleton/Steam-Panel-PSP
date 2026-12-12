# Steam Panel for PSP v2.0.0

**Upgrading from v1.5.5? Back up your settings and install [stable-build.zip](https://github.com/skoleton/Steam-Panel-PSP/releases/download/v2.0.0/stable-build.zip) manually.** Copy the full PSP folder and replace SteamPSPBridge on Windows. The separate PBP cannot install new runtime assets. Keep your private steam.ini.

## PSP

- Increased the heap from 8 to 10 MiB. Reduced Steam Foil texture memory with 16-bit textures and skipped calculations behind card artwork.
- Batched storage writes and grouped cached images in DAT files. Avatar preloading covers five friend pages.
- Added staged sync progress, a connection-mode indicator and automatic reconnection after pairing. Standalone supports up to 30 friends and Bridge up to 1,000.
- Added PMF backgrounds at up to 30 FPS and multiple bitrate choices. Reconvert older custom PBG clips from the original video.
- Added a two-column trading card catalog with previews, page numbers and a saved selection of up to 16 cards. Choose Steam, Original or Off for Foil glow.
- Expanded diagnostics with memory, asset and storage views. Two reset options let you keep or remove steam.ini.

## SteamPSPBridge for Windows

- Added a dashboard with live activity, transfer progress, friend filtering, cache controls and quick access to logs.
- Added account sync during pairing and higher-quality artwork for PSP. Cached assets can be reused after disconnecting.
- Added a rare achievement search with up to 100 results and a maximum of five per game.
- Added inventory scanning, parallel card image preparation and transfers of up to 32 cards per batch.
- Added PMF conversion for clips up to 20 seconds at 384–1500 kbps and delivery over Wi-Fi.

## Downloads

| File | Use |
| --- | --- |
| stable-build.zip | Full installation for PSP and Windows, with documentation |
| psp-update.pbp | PSP executable only, identical to the bundled EBOOT.PBP |
| SteamPSPBridge.exe | Windows companion only |

[Installation and troubleshooting](https://github.com/skoleton/Steam-Panel-PSP/blob/v2.0.0/USER-GUIDE.txt)

The automatic source archives contain the earlier v1.5.5 application sources with updated documentation. Use the release assets for v2.0.0.
