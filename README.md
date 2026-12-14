# Steam Panel for PSP · v2.0.0

**AI** 

First things First. Yes AI help me with this project, and i know hows things are around AI today, slops everywhere. I do own PsP-1000 and it was just collecting dust so with help of ChatGPT we make this project. Its not perfect but with verzion v2.0.0, i feel like its getting it shape, But If anyone wants to rebuild it or make batter version of this. Just go for it!

# Whats Steam Panel?

See who's playing, follow your Steam downloads and display your profile on a 480 × 272 PSP screen. Use the PSP on its own or pair it with **SteamPSPBridge** on Windows over Wi-Fi.

**[Download the complete v2.0.0 ZIP](https://github.com/skoleton/Steam-Panel-PSP/releases/download/v2.0.0/stable-build.zip)** · [User guide](USER-GUIDE.txt) · [Release notes](CHANGELOG.md) · [Report a problem](https://github.com/skoleton/Steam-Panel-PSP/issues)

> [!IMPORTANT]
> **Upgrading from v1.5.5? Install the full ZIP manually.** Back up your PSP folder, especially `steam.ini` and personal backgrounds. The old updater can replace EBOOT.PBP but cannot install the new runtime files, PMF backgrounds or Windows companion. Use the same version on both devices.

## Get started

1. Download **stable-build.zip** from Releases. GitHub's automatic source archives do not include the ready-to-run apps.
2. Extract the ZIP. Copy the included `PSP` directory to the root of your Memory Stick. Confirm that `PSP/GAME/SteamPanel/EBOOT.PBP` exists alongside the runtime files.
3. Enable homebrew, switch WLAN on and configure a working PSP network connection. Start **Steam Panel** from **Game → Memory Stick**.
4. Open **Triangle → Connections → Steam account**. Enter your [Steam Web API key](https://steamcommunity.com/dev/apikey) and 17-digit SteamID64. Alternatively, copy `steam.example.ini` to `steam.ini` beside EBOOT.PBP and fill in both fields.
5. For Bridge features, run `PC/SteamPSPBridge.exe` on a trusted Windows PC. Choose **Pair automatically** on the PC and in the PSP's SteamPSPBridge settings. Compare the verification codes before accepting.

Keep your API key private. Pairing can copy your Steam configuration to the PC. Never post your INI files or pairing credentials.

## Which mode should I use?

| Feature | Standalone | With SteamPSPBridge |
| --- | --- | --- |
| Friend status and games | Up to 30 friends | Up to 1,000 friends |
| Avatars | Small downloads and cached artwork | Higher-quality artwork cached for later |
| Profile and achievements | Direct Steam requests | PC-assisted sync and rare achievement search |
| Trading cards | Display saved cards | Scan inventory and transfer a catalog |
| Steam download progress | Unavailable | Speed, progress and remaining time |
| Animated backgrounds | Play installed PMFs | Convert and send custom clips over Wi-Fi |

Steam privacy settings and available data determine what appears. The panel supports English, Czech, Russian and Japanese. It targets PSP-1000 with ARK-4 Live. Windows is optional for standalone use.

## Quick controls

| Button | Action |
| --- | --- |
| R / L | Open Profile / return to Friends |
| Triangle | Settings or help for the highlighted setting |
| Circle on Friends | Pause paging to edit favorites, then save and resume |
| D-pad and X | Navigate and confirm |
| Square in the card catalog | Save the selection |
| START | Toggle FPS and RAM |
| Hold L + R for three seconds | Open or close diagnostics |

## Release files

- **stable-build.zip** contains both applications, PSP runtime files, backgrounds, documentation and third-party notices.
- **psp-update.pbp** is the PSP executable for the updater. The copy at the ZIP root is identical to `PSP/GAME/SteamPanel/EBOOT.PBP`. Leave it on your PC during a full installation.
- **SteamPSPBridge.exe** is also available separately for Windows users updating only the companion.

The v2.0.0 release updates the packaged apps and documentation. The repository's PSP and Bridge source directories still represent v1.5.5. Building those directories will not reproduce the v2.0.0 binaries.

## Project and credits

Steam Panel is an independent homebrew project unaffiliated with Valve or Sony. See [third-party notices](THIRD_PARTY_NOTICES/) for bundled components.

The project owner directed the design and tested features on PSP hardware. OpenAI Codex assisted with implementation, log analysis, test fixtures, builds and documentation. AI image generation helped develop the initial artwork concept. The owner refined the final artwork in GIMP.
