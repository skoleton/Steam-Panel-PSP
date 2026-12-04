# Steam Panel for PSP

Steam Panel gives a PSP a dedicated screen for Steam friends, the games they are playing, and recent achievements. The optional Windows companion, **SteamPSPBridge**, adds live download progress, speed, and remaining time over the local network.

Tested on a **PSP-1000 with ARK-4 Live**. The app uses the PSP's native 480 × 272 display. English, Czech, Russian, and Japanese are available.

## Install on PSP

1. Download [stable-build.zip](../../releases/latest/download/stable-build.zip) for a complete installation. The ZIP includes the PSP updater, its certificate file, and SteamPSPBridge.
2. Extract it and copy the `PSP` folder to the root of your Memory Stick. For an update, merge folders and keep your existing `steam.ini` and `view.ini`.
3. Configure an Infrastructure Mode network in PSP Network Settings, turn on WLAN, and check the PSP's clock. If you use ARK-4 Live, activate it with ARK Loader.
4. Launch Steam Panel from **Game → Memory Stick**, then select your Wi-Fi profile.
5. Press Triangle and open **Settings → API Customizations** to enter your Steam Web API key and 17-digit SteamID64. Alternatively, copy `steam.example.ini` to `steam.ini` beside `EBOOT.PBP` and fill in both fields. Keep your key private.

Friends and achievements use the Steam Web API directly. The information available depends on Steam account privacy and the stats each game exposes.

## Optional Windows Bridge

1. Extract and launch `SteamPSPBridge.exe` on a Windows PC on the same local network as your PSP. Allow private-network access if Windows Firewall prompts you.
2. Right-click the round **SPSPB** tray icon and choose **Enable automatic pairing**.
3. Within 60 seconds, choose **Settings → Bridge Customizations → Pair automatically** on PSP. If discovery fails, use the manual pairing options in both apps.
4. For exact download progress, choose **Start Steam for exact progress** in the Windows tray menu. This may restart Steam. A value prefixed with `~` is an estimate based on Steam logs.

After five failed polls, the PSP pauses Bridge communication. Choose **Retry Bridge connection** in the same settings menu to reuse the saved pairing. Pair again if your PC address changed.

## In-app updates

Starting with v1.0.2, both apps check GitHub once after startup. On PSP the check waits for Wi-Fi. SteamPSPBridge shows the notification in the Windows tray. Notifications appear only for a newer compatible release. Installation starts when you confirm it.

Use **Settings → App updates → Check for updates** on PSP, or **Check for updates** in the SteamPSPBridge tray menu. Each app downloads its own file from an eligible numbered GitHub release and verifies its SHA-256 digest before installing. Restart the PSP app after installation. The Windows Bridge restarts itself.

A first-time PSP installation of the updater requires its companion `github-ca.pem` next to `EBOOT.PBP`. The update asset `psp-update.pbp` replaces only `EBOOT.PBP` on an updater-enabled installation. Keep your existing configuration files. The updater keeps the previous executable as a backup.

## Controls and settings

| Control | Action |
| --- | --- |
| Triangle | Open Settings or show More info |
| X | Confirm in Settings or refresh on the main screen |
| Circle | Go back in Settings |
| Left / Right or L / R | Change friends page |
| HOME | Open the PSP system exit prompt |
| Hold L + R for 3 seconds | Toggle the debug overlay |

Extreme Power Save dims the display, applies Dark Mode, pauses Bridge communication, and refreshes Steam roughly every two minutes while Wi-Fi stays connected. Its default CPU limit is 100 MHz. AC Charging Cap defaults to 80% / 10% on a clean install. It pauses battery charging at the upper limit while the adapter can continue to power the PSP.

See [the full user guide](USER-GUIDE.txt) for more controls, battery settings, and troubleshooting.

## Report a problem

Include your PSP model, firmware, app version, and steps to reproduce. For Bridge issues, collect both logs during the same test:

- **PSP** — enable **Settings → Debug.log**, reproduce the issue, then exit normally. Find the log at `PSP/GAME/SteamPanel/Debug.log`.
- **Windows** — find the log at `%LOCALAPPDATA%/SteamPanelPSP/Bridge.log`.

Review the logs before posting them publicly. Keep `steam.ini`, your Steam API key, and the Bridge pairing code private.

## Source and builds

| Path | Contents |
| --- | --- |
| [psp/](psp/) | PSP application, kernel power module, UI assets, and runtime files |
| [bridge/](bridge/) | Windows tray companion in C# and its application icon |
| [release/](release/) | GitHub release notes |
| [THIRD_PARTY_NOTICES/](THIRD_PARTY_NOTICES/) | Notices for bundled fonts and libraries |

On Windows, run `./bridge/build.ps1` from PowerShell. It uses the Windows .NET Framework C# compiler and writes `dist/SteamPSPBridge.exe`.

Run `./psp/build.ps1 -PspDev <toolchain-path> -PspDeps <dependency-prefix>` to build PSP files into `dist/PSP/GAME/SteamPanel`. This requires a Windows PSPDEV toolchain with PSPSDK and PSP builds of SDL2, SDL2_image, SDL2_ttf, FreeType, HarfBuzz, JPEG, PNG, bzip2, zlib, curl, and mbedTLS. Use curl built with the mbedTLS backend. `-PspDeps` points to the prefix containing the external `include/` and `lib/` directories. The build scripts do not install dependencies.

## Use of AI

OpenAI Codex (ChatGPT) assisted with writing and revising the PSP and Windows code, interpreting diagnostic logs, preparing test fixtures and builds, and drafting the documentation. Image generation helped produce the first Steam Panel artwork concept. The release icons were then adjusted in GIMP, and the project owner provided the final artwork.

The project owner chose the features and visual direction, tested the app on a physical PSP-1000, and supplied feedback and logs. We also used PPSSPP and local Windows tests to exercise specific failure cases.

Steam Panel for PSP is an independent homebrew project.
