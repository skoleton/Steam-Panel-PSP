# Steam Panel for PSP

Steam Panel gives a PSP a dedicated screen for Steam friends, recent achievements, and your Steam profile. The optional Windows companion, **SteamPSPBridge**, adds live download progress, speed, and remaining time over the local network.

Built for **PSP-1000 with ARK-4 Live**, with a 480 × 272 display and support for English, Czech, Russian, and Japanese.

## Stable v1.5.5

- Animated backgrounds with five 30 FPS presets and custom clips converted by SteamPSPBridge and sent over Wi-Fi.
- Four Settings categories, adjustable panel opacity and outlines, and new PSP menu artwork.
- Animated transitions between Friends and Profile, a green playing count, and persistent favorites.
- Configurable Profile refresh under Settings → Connections → Steam API. Default 5 minutes, range 3–60 minutes.
- More reliable background reception when Wi-Fi reconnects or PSP assigns a socket number above 63.

Install the full stable-build.zip to get the PSP runtime, presets, and SteamPSPBridge. Merge the PSP folder at the root of the Memory Stick. DEV.TEST settings can be migrated by copying steam.ini, view.ini, favorites.ini and any custom backgrounds from SteamPanelDevTest to SteamPanel.

On Friends, Circle pauses pages for editing favorites. Up/Down selects a friend, Left/Right changes page, X toggles the star, and Circle saves and resumes. START toggles FPS and RAM.

## Install on PSP

1. Download [stable-build.zip](../../releases/latest/download/stable-build.zip) for the PSP app, its runtime files, and SteamPSPBridge.
2. Extract it and copy the `PSP` folder to the root of your Memory Stick. For an update, merge folders and keep your existing `steam.ini`, `view.ini`, and `ImageCache`.
3. Configure an Infrastructure Mode network in PSP Network Settings, turn on WLAN, and check the PSP's clock. If you use ARK-4 Live, activate it with ARK Loader.
4. Launch Steam Panel from **Game → Memory Stick**, then select your Wi-Fi profile.
5. Press Triangle and open **Settings → Connections → Steam API** to enter your Steam Web API key and 17-digit SteamID64. Alternatively, copy `steam.example.ini` to `steam.ini` beside `EBOOT.PBP` and fill in both fields. Keep your key private.

Friends and achievements use the Steam Web API directly. The profile also uses public Steam Community data. The available fields depend on your Steam profile, game details, and inventory privacy settings, as well as what Steam exposes for each game.

## Animated backgrounds

Open Settings → Appearance → Animated background. A fresh install uses Endless Summer and 30% panel opacity. Change opacity and outlines under Theme. To send your own clip, choose the background converter in the Windows dashboard, then select Receive from Bridge on PSP. Keep both devices on the same local network.

## Optional Windows Bridge

1. Extract and launch `SteamPSPBridge.exe` on a Windows PC on the same local network as your PSP. Allow private-network access if Windows Firewall prompts you. Look for its round **SPSPB** icon by the clock or under the hidden icon arrow.
2. Double-click the icon to open the dashboard, or right-click it for the tray menu. Choose **Enable automatic pairing**.
3. Within 60 seconds, choose **Settings → Bridge Customizations → Pair automatically** on PSP. If discovery fails, use the manual pairing options in both apps.
4. For exact download progress, choose **Start Steam for exact progress** in the Windows tray menu. This may restart Steam. A value prefixed with `~` is an estimate based on Steam logs.

After five failed polls, the PSP pauses Bridge communication. Choose **Retry Bridge connection** in the same settings menu to reuse the saved pairing. Pair again if your PC address changed.

Enable **Start Bridge at Windows sign-in** to start it in the tray after logging in. Existing Bridge startup entries are upgraded when v1.5.5 launches from the registered path. Closing the dashboard keeps the Bridge running. Choose **Exit** in the tray menu to stop it.

## In-app updates

Starting with v1.0.2, both apps check GitHub once after startup. On PSP the check waits for Wi-Fi. SteamPSPBridge shows the notification in the Windows tray. Notifications appear only for a newer compatible release. Installation starts when you confirm it.

Use **Settings → App updates → Check for updates** on PSP, or **Check for updates** in the SteamPSPBridge tray menu. Each app downloads its own file from an eligible numbered GitHub release and verifies its SHA-256 digest before installing. Restart the PSP app after installation. The Windows Bridge restarts itself.

The PSP updater uses `github-ca.pem` next to `EBOOT.PBP`. A `psp-update.pbp` asset replaces only the executable, so v1.5.5 is distributed to PSP users as the full ZIP. The Windows Bridge can update separately using the release's `SteamPSPBridge.exe` asset. Each updater keeps the previous executable as a backup.

## Controls and settings

| Control | Action |
| --- | --- |
| Triangle | Open Settings or show More info |
| X | Confirm in Settings or toggle a favorite while editing |
| Circle | Go back in Settings |
| Left / Right | Change friends page |
| R / L | Open Steam Profile / return to Friends |
| HOME | Open the PSP system exit prompt |
| Hold L + R for 3 seconds | Toggle the debug overlay |

Extreme Power Save dims the display to 1%, applies Dark Mode, pauses Bridge communication, and refreshes friends and achievements roughly every two minutes while Wi-Fi stays connected. The CPU target stays at 100 MHz during refreshes. The mode menu shows the PSP's current clock. AC Charging Cap defaults to 80% / 10% on a clean install. It pauses battery charging at the upper limit while the adapter can continue to power the PSP.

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

Run `./psp/build.ps1 -PspDev <toolchain-path> -PspDeps <dependency-prefix>` to build PSP files into `dist/PSP/GAME/SteamPanel`. Use a Windows PSPDEV toolchain with PSPSDK and PSP builds of SDL2 2.32.10, SDL2_image, JPEG, PNG, zlib, curl, and mbedTLS. Use curl built with the mbedTLS backend. `-PspDeps` points to the prefix containing the external `include/` and `lib/` directories.

The PSP build caches the matching SDL2 source archive in `psp/.deps` and verifies its SHA-256 hash before extraction. Pass `-SdlSource` to use an existing SDL2 2.32.10 source checkout. The repository includes the generated BMFont assets. To rebuild them after text changes, install Pillow and fontTools and run `python psp/build_bitmap_fonts.py psp/runtime/BitmapFonts`.

## Use of AI

OpenAI Codex (ChatGPT) assisted with writing and revising the PSP and Windows code, interpreting diagnostic logs, preparing test fixtures and builds, and drafting the documentation. Image generation helped produce the first Steam Panel artwork concept. The release icons were then adjusted in GIMP, and the project owner provided the final artwork.

The project owner chose the features and visual direction, tested the app on a physical PSP-1000, and supplied feedback and logs. We also used PPSSPP and local Windows tests to exercise specific failure cases.

Steam Panel for PSP is an independent homebrew project.
