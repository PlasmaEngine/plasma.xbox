# plasma.xbox

Xbox services platform backend for Plasma Engine's Platform Services, built on the public PC Microsoft GDK.

| Capability | Xbox feature |
| --- | --- |
| Identity | XUser sign-in, gamertag, gamer picture |
| Achievements | Title-managed achievements (progress updates, 100% unlocks) |
| Stats | Title-managed stats |
| Leaderboards | Title-managed stat leaderboards (global, social, around user) |
| Friends | Social relationships, profiles, presence, avoid list |
| Presence | Rich presence strings configured in Partner Center |
| Entitlements | XStore game licence and add-on (DLC) licences |
| Overlay | Achievements, profile card, Store product and purchase pages |
| Cloud saves | XGameSave, one container per slot |

Lobbies, matchmaking, invites, transport and voice are not provided.

## Requirements

- **Build:** the PC Microsoft GDK, October 2026 (2610) or newer. The installer sets `GameDKCoreLatest`; set `GDK_ROOT` to pin another release. Only the `windows` half of the GDK is used.
- **Run:** copy `libHttpClient.dll` and `XCurl.dll` from `<GDK>\windows\bin\x64` beside the game executable. Gaming Services must be installed on the PC. The package does not redistribute any GDK file.
- **Title:** a title registered in Partner Center with Xbox services enabled, and a test account in its sandbox.

## Configuration

In `RuntimeConfigs/PlatformServices.ddl`, list `xbox` first in the backend order and give it a settings block:

| Setting | Meaning |
| --- | --- |
| `TitleId` | Title id from Partner Center, as hex text (`"6B2F1A3C"`) |
| `Scid` | Service configuration id. Without it only licences and the Store UI work |
| `MsaAppId` | MSA app id, used for an unpackaged build without a `MicrosoftGame.config` |
| `StoreId` | The game's 12-character Store ID, for the Store page |
| `GameConfigFile` | Path of a `MicrosoftGame.config` to use instead of the one beside the executable |
| `SignInSilently` | Add the default user at startup without UI (default `true`) |
| `SyncSavesOnDemand` | Open cloud saves in sync-on-demand mode (default `false`) |

The game config is taken from `GameConfigFile`, else from `MicrosoftGame.config` beside the executable. If neither exists and `TitleId` and `MsaAppId` are set, a minimal config is passed to the runtime inline.

Backend ids in `PlatformDefinitions.ddl`:

- Achievements: the achievement id from Partner Center.
- Stats and leaderboards: the title-managed stat name.
- DLC: the add-on's Store ID.
