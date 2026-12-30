# Native plugins, platform SDKs and HTTPS

(A port's own conversion steps, `--plugin`: [Converter plugins](#converter-plugins-a-ports-own-conversion-steps).)

A desktop build ships its native plugins as x86/x86-64 (or macOS) libraries in `<Game>_Data/Plugins`;
none of them loads on ARM. What a port can give each library the game's managed code calls:

| use | what the runtime does | for |
|---|---|---|
| `lib <file>` | an ARM build in the port's `lib/` (beside `libunity.so`): an Android (bionic) library is loaded by the loader like Unity's own; a Linux (glibc) one becomes a host library (`so_map_library`) | FMOD, Wwise (for sound), open-source plugins built for ARM |
| `host <lib>` | a library of the handheld's system, e.g. `libsqlite3.so.0` | SQLite (Mono.Data.Sqlite), others on request |
| `stub <id>` | a built-in library that answers as a PC on which that service's client is not running or not installed; for Wwise a silent sound engine made of the game's own entry points ([below](#wwise)) | Steamworks, CSteamworks, Discord Game SDK, Discord RPC, Epic Online Services, Wwise |
| `none` | `dlopen` fails: `DllNotFoundException` at the first call, as on a PC without that library | everything else |

Nothing here grants entitlements, fakes a sign-in or bypasses DRM: a stub's only answers are the
failures a PC without the service gives (Wwise's: a sound engine that plays nothing).

## The survey and the plugin map

`pmu plugins <Game>_Data [--map plugins.map] [--json report.json] [--plugin-map port.json]`
(convert/pmunity/plugins.py) reads the game's assemblies (convert/pmunity/clrmeta.py: the ImplMap,
ModuleRef, method signature and constant tables of every assembly that is not Unity's or the .NET
runtime's) and the files in its Plugins folders, and reports for every library the managed code
P/Invokes: the entry points, which assemblies and types call it, the desktop files that match it,
the SDK it is (a table of known names), the use the port gets by default and why. `pmunity
android-data` runs the same survey: its warnings say what each library becomes, and
`android_data_report.json` has the whole report under `plugins` (`modules`, `files`, `fmod`, `map`).

android-data writes `plugins.map` into its output folder and beside the APK (`zip/`), where ua_host
reads it (`<root>/plugins.map`, or `UA_PLUGIN_MAP=<file>`):

```
map fmodstudio lib libfmodstudio.so
map steam_api stub steam
map GalaxyCSharpGlue none
sig fmodstudio FMOD_Studio_VCA_SetVolume i i,f
map AkSoundEngine stub wwise
fn AkSoundEngine CSharp_LoadBank__SWIG_4 i z,p,p,i,r
const AkSoundEngine AkCallbackType.AK_Bank 1073741824
```

(`fn` and `const` lines: the entry points and constants of a stub made of the game's own entry
points, [Wwise](#wwise).)

A port changes any entry with `--plugin-map <json>` (port configs carry it as `"plugins"`):

```json
{"plugins": {"sqlite3": {"use": "host", "lib": "libsqlite3.so.0"},
             "discord_game_sdk": {"use": "stub"},
             "fmodstudio": {"use": "lib", "file": "libfmodstudio.so"},
             "StandaloneFileBrowser": "none"}}
```

Rules ua_host follows (runtime/host/plugins.c, logged as `[plugins]` lines):
- The names a DllImport name is registered under are the ones Mono and libunity try: `fmodstudio`,
  `libfmodstudio.so`, `libfmodstudio`, `fmodstudio.so`.
- An ARM library in `lib/` always wins over a `stub`, `none` or `host` entry. An Android library must
  carry Android's name for it (`lib<name>.so`): libunity loads plugins through
  `UnityPlayer.loadLibrary(name)` (which also runs their `JNI_OnLoad`), then Mono opens them.
- Every glibc library of the player's architecture in `lib/` is mapped to its names even without a
  map line (a porter can drop in a Linux ARM build); its DT_NEEDED entries that are in `lib/` are
  loaded first (`libfmodstudio.so.13` needs `libfmod.so.13`, also found as `libfmod.so`).
- Defaults that change nothing for a game that works today: `none` lines only refuse what was not
  there; SDL2, OpenAL and libudev (Rewired's Linux path) are left to Mono's dllmap and the loader
  (`keep` in the report); steam_api's stub was already registered for `libsteam_api.so`.

### Float arguments (`sig` lines, removed)

The 32-bit player's Mono passed floats in core registers (softfp), so ua_host built a thunk for each
glibc entry point with float arguments from the `sig` lines android-data wrote. That went with armhf
on 2026-11-28 (tag `last-armhf`): AAPCS64 is the same on both sides, android-data writes no `sig`
lines, and ua_host ignores those of an older plugins.map.

## FMOD

Unity's FMOD for Unity integration P/Invokes FMOD Engine (`fmod` and `fmodstudio`; since FMOD 2.02
the core API is imported from `fmodstudio` too). FMOD's licence makes it free for small developers,
but every download needs an FMOD account: the port tools never ship FMOD, and the porter (or the
player, in a port's setup) supplies FMOD's ARM libraries of the game's FMOD version.

**Default: ua_host's built-in FMOD** (`stub fmod`, under both `fmod` and `fmodstudio`;
runtime/host/fmodstub.c). Without FMOD's libraries every call of the integration would throw
`DllNotFoundException` (Blasphemous, FMOD 1.10: 3,464 times at its title screen, from
`RuntimeUtils.EnforceLibraryOrder`'s `FMOD5_Memory_GetStats`, and `RuntimeManager` never
initializes). The built-in FMOD answers the whole API as an FMOD that plays nothing: written from
FMOD's public API names and documented results (the 546 entry points FMOD for Unity 1.10 declares,
runtime/host/fmodstub_names.h), no FMOD code, header or data.

| calls | answer |
|---|---|
| `System_Create`, `Studio_System_Create` / `Initialize` / `GetLowLevelSystem` / `GetCoreSystem`, `Memory_GetStats`, `GetVersion` (echoes the caller's header version, default 1.10.13) | success, valid handles |
| `LoadBankFile` / `LoadBankMemory`, `Bank_GetLoadingState` / `GetSampleLoadingState`, `EventDescription_GetSampleLoadingState` | success, `LOADED` (nothing waits for samples); `Bank_GetPath` `bank:/<file name>` |
| `LookupID`, `GetEvent` / `GetEventByID`, `LookupPath`, `EventDescription_GetPath` | a GUID for every path (a hash of it), a description for every GUID, the path back |
| `CreateInstance`, `Start`, `Stop`, `Release`, `IsValid`, `GetPlaybackState` | a valid instance until it is released; `STOPPED` (a started instance has nothing to play, so nothing waits for its end) |
| parameters (`SetParameterValue`, `GetParameter` + `ParameterInstance_SetValue` / `GetValue`, FMOD 2.x `*ParameterByName`/`*ByID`/`*WithLabel` and `Studio_System_*` global parameters), instance volume, pitch, paused, properties, user data, callbacks | kept and given back; callbacks are never called |
| `GetBus` / `GetVCA`, `Bus_SetVolume` / `GetVolume` / `SetPaused` / `SetMute`, the master channel group's volume | kept and given back (the options menu reads back what it set) |
| `GetSoundInfo` (programmer sounds) | `ERR_EVENT_NOTFOUND` |
| every other entry point | `FMOD_OK`, nothing written |

**Sound: ua_host's own FMOD player.** With `UA_FMOD_DATA=<dir>` (the launcher sets it when the setup
converted the banks, `fmod.banks` in port.toml: `pmu fmod`) the built-in FMOD plays the game's banks
with runtime/host/fmplay.c ([fmod-player.md](fmod-player.md): the format and what step 1 plays): paths
and GUIDs come from the strings bank, events, parameters (by name and index, with their
descriptions), playback states, timeline positions, volumes, pause, buses and the master channel
group's volume reach the player; the game's callbacks it asked for (timeline markers and beats,
programmer sounds with `getSoundInfo` / `createSound` / `Sound::getLength` from the voice-over banks'
sound tables, stopped, created, destroyed) are called on the game's thread from
`Studio::System::update`, as with `DEFERRED_CALLBACKS`. A released instance stays valid until it has
stopped. The mix goes into the game's OpenSL ES output like the Wwise player's.

`UA_FMOD_TRACE=1`
logs bank loads. An FMOD library in `lib/` (below) is used instead of it. Test: `test_plugins fmod`
(runtime/host/test/plugins_test.sh), as the integration calls it.

**Route to sound: FMOD's own Android libraries**, of the same version as the game's integration, in the
port's `lib/`:

| | |
|---|---|
| files | `libfmod.so` and `libfmodstudio.so` (FMOD 2.02+: both; the core is reached through `libfmodstudio.so`'s dependency), and the DSP plugins the game's FMOD settings load (e.g. `libresonanceaudio.so`) |
| ABI | `arm64-v8a` (the arm64 player) |
| from | FMOD Engine `<version>` for Android (`fmodstudioapi<XXYYZZ>android.tar.gz`: `api/core/lib/<abi>/`, `api/studio/lib/<abi>/`), or FMOD for Unity `<version>` (the Android libraries in the `.unitypackage`) |
| version | exactly the game's (`pmu plugins` prints it); FMOD keeps the API within a major line (2.02.x), and the integration passes its header version to `System_Create` |

Why this route: these libraries are Android code like Unity's player (arm64-v8a); they need only what the runtime already gives Unity's own built-in FMOD (bionic
through the loader: their imports are libc, libm, libdl and liblog; OpenSL ES through the android
shims, which play through SDL2 or, when a sound server holds the card, `pw-cat`/`pacat`); and they
read their banks as plain files. FMOD's Linux libraries would output through ALSA or PulseAudio
themselves, which fails where PipeWire holds the card (the reason the OpenSL shim has its pipe
output). They still work as `lib` entries (glibc libraries in `lib/` are mapped), e.g. on a host
with a sound server.

What the runtime adds for FMOD:
- `org.fmod.FMOD` (runtime/jni/up_fmod.c), the Java class FMOD's Android library calls
  (`checkInit`, `getAssetManager`, `getOutputSampleRate`, `getOutputBlockSize`, `supportsLowLatency`,
  `supportsAAudio`, `getAudioDevices`, ...). A desktop build of the integration never calls
  `FMOD.init(activity)` (that call is compiled for Android only), so the class answers as initialized
  with the activity. Low latency and no AAudio make FMOD's automatic output OpenSL ES.
  `org.fmod.AudioDevice` (the AudioTrack output) refuses to start, logged: FMOD then fails its
  output and the integration falls back to no sound.
- Bank paths. The integration loads banks from `Application.streamingAssetsPath`
  (`jar:file://<obb>!/assets/...` on Android) or, with the Android platform in its settings, from
  `file:///android_asset/...`; FMOD opens neither inside an OBB. android-data keeps `*.bank` files
  out of the OBB, beside the APK in `assets/` (`--loose-assets <glob>` for others, on by default
  when the game uses FMOD), and ua_host's dlsym hook wraps `FMOD_Studio_System_LoadBankFile`,
  `FMOD5_System_CreateSound`/`CreateStream` (file names only) and `FMOD5_System_LoadPlugin`
  (the desktop `<dataPath>/Plugins/lib<x>.so` layout -> `lib/lib<x>.so`) to give FMOD those files.
- The version, from the game: the integration's `FMOD.VERSION.number` (the header version its
  `System_Create` calls pass), its DllImport names and `dllSuffix`, and the desktop libraries' Linux
  SONAME line (`libfmodstudio.so.13` = 2.02), Windows version resource or macOS bundle version;
  `pmu plugins` says which files of which release to supply (the `fmod.supply` part of the report).

**Test double.** runtime/host/test/fmod_double.c implements the ~200 FMOD Studio and core calls
the integration makes, from FMOD's public API names and documented signatures (no FMOD code or
header), logging every call; it is built both as an NDK-style Android library and as a glibc
library (`runtime/host/test/plugins_test.sh`). In the unit test (`test_plugins lib`) a caller
standing in for Mono goes through the loader and `plugins.map`; in
the emulated rig it replaces `libfmodstudio.so` for a corpus game (results below).

## Other SDKs

| SDK | DllImport | default | what happens |
|---|---|---|---|
| Steamworks (Steamworks.NET 9+, Facepunch) | `steam_api`, `steam_api64` | stub `steam` | `SteamAPI_Init*` fail as without a running Steam client (runtime/host/steamstub.c) |
| Steamworks.NET before 9.0 | `CSteamworks` | stub `csteamworks` | `Init`/`InitSafe` false, `RestartAppIfNecessary` false; the interface accessors (`SteamClient_`, `SteamGameServerClient_`) NULL, so Steamworks.NET throws its own "Steamworks is not initialized." before any `ISteam*_` call, as on a PC without Steam (2017.2.0f3: a game's 601 Steam calls go through that check) |
| Steam encrypted app tickets | `sdkencryptedappticket` | none | only reached after a successful Steam init |
| Discord Game SDK | `discord_game_sdk` | stub `discord_game_sdk` | `DiscordCreate` -> `NotRunning`; the C# wrapper throws `ResultException`, as without a Discord client |
| Discord RPC | `discord-rpc` | stub `discord-rpc` | every call does nothing (never connects) |
| Epic Online Services | `EOSSDK-*` | stub `eos` | `EOS_Initialize` succeeds, `EOS_Platform_Create` gives no platform (NULL) |
| GOG Galaxy | `GalaxyCSharpGlue`, `Galaxy64` | none | the SWIG glue's first call throws `DllNotFoundException` (GOG builds catch Galaxy failures; Cuphead's does) |
| Discord Social SDK | `discord_partner_sdk` | none | no stub yet |
| FMOD Studio | `fmodstudio`, `fmod` | stub `fmod` | every call succeeds, nothing plays ([FMOD](#fmod)); FMOD's ARM libraries of the game's version in `lib/` play the sound instead |
| Wwise | `AkSoundEngine` | stub `wwise` | a sound engine made of the game's own entry points: every call succeeds, banks load, the bank-loaded and end-of-event callbacks reach the game; ua_host's own player plays the banks the setup converted ([the player](#the-player-runtimehostwwplayc)), else it is silent ([Wwise](#wwise)); an ARM `libAkSoundEngine.so` of the game's version in `lib/` plays the sound instead |
| SQLite | `sqlite3` | host `libsqlite3.so.0` | the system's library (32-bit for the armv7 player); missing: `DllNotFoundException` as before |
| StandaloneFileBrowser | `StandaloneFileBrowser` | none | no file dialogs on a handheld |
| Burst | (no DllImport: `lib_burst_generated`) | - | absent on ARM: Burst runs the managed versions of its jobs |
| Unity's Linux launcher | (`ScreenSelector.so`) | - | the desktop player's own dialog; never used |
| Windows / macOS system libraries | `kernel32`, `user32`, `/System/Library/...` | - | fail as on a Linux PC |

Survey: the ten corpus games (free itch.io Linux Mono builds, 2017.4 - 2022.3; `pmu plugins`
reads every one: `PMUNITY_GAMES=... python -m unittest tests.test_plugins`) and the Plugins folders
of 68 free Linux Mono builds from itch.io's listings (their zip directories, read with range
requests): Burst in 17 of them, Steamworks 11, Discord Game SDK 3, FMOD Studio with Resonance
Audio 3, SQLite 1, StandaloneFileBrowser 1, CSteamworks 1, Unity's ScreenSelector 26. None ships GOG
Galaxy, EOS or Wwise for Linux; Cuphead's macOS build P/Invokes GOG Galaxy and CSteamworks. A
GOG Linux build of a 2017.4 game ships Wwise 2017.2 (x86 and x86-64): with the built-in stub it
loads past its loading screen in the emulated rig, silent. Of 76
free Android builds, one ships FMOD's Android libraries (its `libfmod.so` needs only `liblog`,
`libm`, `libdl`, `libc`, all provided) and one Wwise's.

## Wwise

Audiokinetic's Wwise reaches a Unity game through its C# integration, a SWIG wrapper whose class
`AkSoundEnginePINVOKE` P/Invokes `AkSoundEngine` (about 1,000 entry points, `CSharp_*`, a different
set in every Wwise version). A desktop build ships the engine as an x86 library
(`Plugins/x86_64/libAkSoundEngine.so`, `AkSoundEngine.dll`, `AkSoundEngine.bundle`), so on the
handheld every call would throw `DllNotFoundException` (the type initializers of the integration's
classes with it: `TypeInitializationException`). That is not a silent game: the integration's
`LateUpdate` throws and logs a stack trace every frame (some 130 MB of log an hour at 60 fps), the
code that loads the first bank dies at its first call, and a game that waits for Wwise's callbacks
(a bank loaded, an event's end) waits forever: a 2017.4 game stayed on its loading screen, waiting
for a flag that only its bank-loaded callback sets.

**What the port does: ua_host's built-in Wwise** (`stub wwise`, the default; runtime/host/wwise.c).
android-data writes, beside the `map` line, one `fn` line per entry point of the game's integration
(the result and argument classes read from its P/Invoke declarations: `b` bool, `i`/`u` signed and
unsigned 32-bit, `l` 64-bit, `f`, `d`, `p` a pointer or SWIG object, `r` a ref/out pointer, `z` a
string) and `const` lines with the game's `AKRESULT` and `AkCallbackType` values. ua_host makes each
entry point a small trampoline that reads its arguments by that signature, by
AAPCS64, and answers:

| calls | answer |
|---|---|
| `Init`, `Term`, `IsInitialized`; base paths, language | success; `IsInitialized` true between `Init` and `Term` |
| `LoadBank` (by name, ID or memory), `UnloadBank`, `PrepareBank` | success and the bank's ID (the ID of its name without the extension, as in the bank's header); with a cookie (the asynchronous variants) the bank callback, delivered at the game's next poll |
| `PostEvent` | a new playing ID; with a cookie and `AK_EndOfEvent` the end-of-event callback (the event ends at once: nothing plays); `CancelEventCallback*` drop callbacks not yet read |
| `SetRTPCValue*`, `ResetRTPCValue`, `SetState`, `SetSwitch`, `GetRTPCValue`, `GetState`, `GetSwitch` | success; the values are kept, so a `Get` gives back what was set |
| `GetIDFromString` | Wwise's ID of the name (32-bit FNV-1 of the lower-case name), as the game's own `AK.EVENTS` constants have it |
| the callback queue (`AkCallbackSerializer_Lock`/`Unlock`, `AkSerializedCallbackHeader_*`, `Ak*CallbackInfo_*_get`) | the records the integration's `AkCallbackManager.PostCallbacks` reads every frame |
| SWIG's objects: `new_<Class>`, `delete_<Class>`, `<Class>_<field>_get`/`_set`, `<Class>_SWIGUpcast` | objects of the stub's own whose fields keep what is set (strings are not given back: a getter gives NULL, which Mono reads as null) |
| everything else | by its result: an `AKRESULT` (SWIG passes enums as a signed int) `AK_Success`, a bool false, an unsigned int, a pointer or a string 0 |

So the game runs as with a sound engine that plays nothing: no exception, no log line per frame, the
loading code goes on. ua_host logs one line for the table (`[wwise] AkSoundEngine: 1004 entry points
...`), `Init` and the first bank loads; `UA_WWISE_TRACE=1` logs every call with its arguments.
Callbacks reach integrations that read their queue through SWIG's accessors (Wwise 2017.1 and later:
`AkSerializedCallbackHeader_pNext_get`); an older one, which reads the records itself, gets none (the
table's log line says so). A real ARM `libAkSoundEngine.so` in `lib/` is used instead of the stub.

**Finding the version.** `pmu plugins` and `port check` read it from the desktop library's code
(the constants `CSharp_GetMajorMinorVersion` / `CSharp_GetSubminorBuildVersion` return, in an x86 or
x86-64 ELF build; else a version string in the library) and the soundbanks' format (each `.bnk`'s
BKHD header under `StreamingAssets/`, and `SoundbanksInfo.xml`'s `SoundbankVersion`: 120 = 2016.2,
125 = 2017.1, 128 = 2017.2, 132 = 2018.1, 134 = 2019.1, 135 = 2019.2, 140 = 2021.1), e.g. `Wwise
2017.2.5 build 6619 (Plugins/x86/libAkSoundEngine.so (its code); 2 soundbanks in
StreamingAssets/Audio/GeneratedSoundBanks/Linux: version 128 (Wwise 2017.2))`. Wwise's effect plugins
beside it (`libAkFlanger.so`, ...) are loaded by the engine itself, never by the game's code.

**Sound: ua_host's own Wwise player.** For banks of version 128 (Wwise 2017.2) the port's setup
converts the game's soundbanks once, `pmu wwise <banks> <port>/wwise` (setup-rs's `crates/wwise`;
`wwise.banks` in port.toml, which `port check` suggests): the events, actions, sounds, containers,
music, buses, RTPC curves and states into a json, the media into a pak (Wwise Vorbis as standard
Ogg Vorbis, with the codebooks read from the game's own `libAkSoundEngine` / `AkSoundEngine.dll` /
`.bundle`, which `port check` looks for; IMA ADPCM as it is). The launcher sets `UA_WWISE_DATA` to that folder, and ua_host's
built-in Wwise plays it ([wwise-player.md](wwise-player.md): the format and what step 1 plays).
Other bank versions stay silent (`pmu wwise` exits 3 and the setup goes on). The box64 route runs
the game's own x86 Wwise under box64, so it needs none of this (at a cost: about three quarters
of a Cortex-A53 core for Enter the Gungeon's sound).

**Sound, two other ways.** Wwise's own engine for ARM: the `libAkSoundEngine.so` (and the effect plugins
the game's project uses) of Wwise's Android SDK of exactly the game's version (`armeabi-v7a`; an
Audiokinetic account), in the port's `lib/` (`{"AkSoundEngine": {"use": "lib", "file":
"libAkSoundEngine.so"}}` in the port's plugin map). Or a **sound backend** for the stub: a glibc
library for the handheld that plays the game's banks, given with `UA_WWISE_BACKEND=<path>`, or
ua_host's own (below, `UA_WWISE_DATA`); the stub keeps doing the plumbing (the entry points, the
integration's objects, the callback queue, the stored game syncs) and calls the backend for what
makes sound.

### The backend interface (runtime/host/wwise.h)

A backend exports `const ua_wwise_backend *ua_wwise_backend_get(const ua_wwise_host *host)`, which
the stub calls at its first call (NULL, or another `version`, keeps the stub silent). Every function
pointer may be NULL.

| `ua_wwise_backend` | called |
|---|---|
| `call(c, &ret)` | first, for every call: `c->api` (`PostEvent`), `c->entry` (`CSharp_PostEvent__SWIG_6`), the classes and the arguments; return 1 to answer it yourself |
| `init(base_path, language)`, `term()`, `render()`, `suspend(on)` | `Init` (an `AKRESULT`), `Term`, `RenderAudio` (once a frame), `Suspend` / `WakeupFromSuspend` |
| `load_bank(name, id, data, size, &bank_id)`, `unload_bank(id)` | a bank by file name (`host->file()` finds it on disk), by ID, or from the game's memory; the result goes to the game, or to its bank callback |
| `post_event(event, game_object, playing_id, flags)` | an event: return 1 while it plays and call `host->event_done(playing_id)` when it ends (the stub then delivers the end-of-event callback the game asked for), 0 if it ended already |
| `stop(playing_id)`, `stop_all(game_object, every)` | `StopPlayingID`, `StopAll` |
| `set_rtpc(id, value, game_object, playing_id, every)`, `set_state(group, state)`, `set_switch(group, value, game_object)`, `post_trigger(id, game_object)` | the game syncs (names are already IDs) |
| `game_object(id, name, registered)`, `set_position(id, position, front, top)` | game objects and their positions (from the game's `AkTransform`) |
| `mix(buf, frames, rate, channels)` (version 2) | the sound: on the host's audio thread, add `frames` frames of `channels` interleaved floats at `rate` Hz into `buf` |

`mix` is how a backend's sound reaches the speakers without a second audio device: when the backend
has one (`version` 2; version 1 backends are still taken, without it), the stub hands it to the
OpenSL ES emulation (`android_sles_set_mix`, runtime/android/opensles.c), which calls it on the
output thread of the game's own player (FMOD's, the first one the game realizes) after the game's
sound is in the buffer, at that player's rate and channels (48000 Hz or `UA_AUDIO_RATE`, stereo); the
16-bit (or 32-bit) samples get the float mix added with clipping. A game with Unity's own audio off
opens no player: the emulation then opens an output of its own for the mix (16-bit stereo at
`UA_AUDIO_RATE`, the same SDL / pipe choice, `ANDROID_SLES_OUTPUT`) and hands it over to the game's
first player if one comes. A program without the emulation (the unit tests) leaves `mix` uncalled.

`ua_wwise_host` gives the backend `event_done(playing_id)`, `event_callback(playing_id, type, fields)`
(a marker, a duration, a music beat: any callback the game asked for, by the game's `AkCallbackType`
value, its info fields by name), `file(name)` (a bank or stream on disk: the base paths the game set,
StreamingAssets beside the APK), `id(name)`, `constant(name, default)` (the game's enum values) and
`log(...)`. Calls come on the game's threads; a backend that plays on its own thread calls the host's
functions from there (they lock). The game's banks are in the OBB unless the port keeps them loose
(`android_data.streaming_assets = "both"` puts StreamingAssets beside the APK).

Tests: `runtime/host/test/plugins_test.sh` (`test_plugins wwise`): Wwise 2017.2's
signatures as android-data writes them, called as Mono calls them: the
results, a bank loaded by name and with a callback, events, the callback queue as `PostCallbacks`
reads it, a cancelled callback, game syncs given back, fields of SWIG objects, a 9-float call; with a
test backend (`wwise_backend.c`): what it gets and an event it ends later. The map's lines:
`convert/tests/test_plugins.py`, setup-rs's `plugins::tests::wwise_fn_lines` (and `map_of_a_game`
with `PMU_PLUGINS_DATA`: pmu's plugins.map of a game, to compare with the Python's).

### The player (runtime/host/wwplay.c)

There is no Wwise for ARM Linux, and a game's own x86 Wwise under box64 costs most of a core of a
4 x Cortex-A53 handheld (some 80 % of one at 60 events/s). So ua_host has a player of its own: pmu's
setup converts the game's soundbanks once ([wwise-player.md](wwise-player.md): per bank a
`<Bank>.uaww.json` with the hierarchy, events, buses, RTPC curves and game sync defaults, and a
`<Bank>.uaww.pak` with the media as standard Ogg Vorbis, Wwise's IMA ADPCM blocks or 16-bit PCM), and
the player, built into ua_host and selected by `UA_WWISE_DATA=<dir>` (no `UA_WWISE_BACKEND`), plays
them. Built in rather than a separate library: nothing more to ship or find, and it uses the host's
output hook directly. Nothing of Audiokinetic's code or data is in it.

- **Banks**: `LoadBank("SFX.bnk")` reads `<dir>/SFX.uaww.json` and maps `SFX.uaww.pak` (the media are
  read from the page cache, not copied); the game gets the bank's ID. A bank without data logs one
  line and stays silent; banks stay loaded (`UnloadBank` succeeds, the data stays mapped).
- **Events**: their actions in order, each after its delay: play, stop, pause and resume (what plays
  under the target node, on the event's game object or on all), their `_all` forms with exceptions,
  set state / switch / RTPC, set and reset bus and node volumes; others are skipped. `PostEvent`
  returns a playing ID that ends (the end-of-event callback, through the host) when everything the
  event started has ended; an event that starts nothing ends at once. An event posted with
  `AK_Marker` gets the markers of the media it plays (`uIdentifier`, `uPosition`, `strLabel`, through
  the host's `event_callback`) as the decoder passes each one's position (one at or past the media's
  end with its last frames), every pass of a loop, before the event's end; a voice stopped earlier
  sends none past where it got to. Games wait on them: a character's sung phrase that ends a cutscene
  at its marker never ends without. `StopPlayingID`, `StopAll`,
  unregistering a game object (which stops what it plays, as in Wwise) and `ExecuteActionOnEvent`
  (stop, pause, resume) work on what the events play.
- **Containers**: random (weights, avoid-repeat), sequence (in order), switch (a game object's switch
  or a state; its default value), layer; step (one child a play) or continuous (all, `loop` times,
  one after another, a delay transition kept). A sound plays its media once, n times or forever
  (between the media's loop points when it has them), after its delay; at a node's playback limit
  the oldest instance under it stops (or, with `limit_newest`, the new one does not play); a node's
  play chance (`prob`) is drawn at each play.
- **Volume and pitch**: a voice's dB and cents are the sums over its sound and every node above it
  (containers, actor-mixers, music nodes), with their random ranges (new values each play), their
  states and their RTPC curves, and its output bus's volume and every parent bus's (with their states
  and RTPCs: the game's volume sliders). An RTPC the game has not set has the Init bank's default.
  Changes take effect at the next mix block, with a gain ramp; a state change moves the gains over
  its state group's fade time (the transition's own, else the group's).
- **Music**: a music switch's decision tree, on its states and switches, picks a playlist or a
  segment; a playlist plays its item tree (sequences and random groups, step or continuous, with their
  loops and weights); a segment plays its tracks' clips at their places on its timeline (trimmed, a
  clip longer than its media looping it; random, sequence and switch tracks pick a subtrack); the
  next segment starts so that its entry cue meets the current one's exit cue, the current one's
  post-exit playing on over it. When the switch's choice changes (a state or switch), the new
  child's first segment follows at the current segment's exit cue, or at once when the transition
  rule syncs immediately (or to a grid, bar or beat, which the player does not follow), with the
  rule's fade-out and fade-in.
- **The mixer**: voices decode in blocks of 512 16-bit frames (stb_vorbis for Ogg Vorbis, an IMA
  decoder of its own for Wwise's block layout, one table lookup a sample, PCM), are resampled to the
  output's rate with their pitch by linear interpolation and added, with a per-block gain ramp, into
  32-bit integer sums (mono sources, most of them, four frames at a time with NEON), which become the
  float stereo mix (mono sources centred at -3 dB a side); at most `UA_WWISE_VOICES` (48) play: a new
  voice past that replaces the quietest one (the oldest of equals), or is dropped if it is the
  quietest itself. The master has a brick-wall peak limiter, as Gungeon's master bus has in Wwise:
  the mix goes out 64 frames (1.3 ms) late, each 32-frame block's gain the ceiling (0.98) over its
  peak, ramping during the block before so no sample passes the ceiling and the gain never jumps,
  recovering with a 60 ms time constant (`UA_WWISE_LIMITER=0`: off). It costs about 1 ns a frame on
  the Mac (by the earlier Mac-to-A53 ratio, about 0.1 % of an A53 core); the 60 events/s bench clipped 342,000 samples a minute
  without it and none with it. The game's calls
  (PostEvent, StopAll, the game syncs, ...) do not wait for the mixer: they are queued and run at
  the start of its next block, as Wwise runs posted events at its next audio frame (only LoadBank
  takes the player's lock; RenderAudio only tries it, since a mix in progress means an output reads
  the mix and there is nothing for it to do), so a mix in progress never holds up the game's thread.
  (Until 2026-11-08 RenderAudio waited for the lock: Enter the Gungeon on muOS without swap had 4 - 7
  frames over 50 ms in its first fight waiting for mixes that read bank pages back from the card;
  none since. test_wwplay checks it: RenderAudio during a 40 ms mix returns at once, and an event
  posted then still plays.) PostEvent answers
  at once with a playing ID for every event the banks have (as Wwise does, also when it ends up
  playing nothing: its end comes through the callback), 0 for an unknown one. When no output reads
  the mix for 0.5 s (none open), `RenderAudio` advances it silently, so events still end.
- **Distance attenuation**: a 3D sound the game places gets its attenuation's volume curve at the
  distance from its game object (`SetObjectPosition`) to the nearest default listener
  (`SetDefaultListeners`), every mix block ([wwise-player.md](wwise-player.md#attenuation)).
- **After a dropout**: an output that ran dry (a busy CPU, a sound server that stood still) has lost
  time for good, but the game went on starting sounds in it. The player measures what its output lost
  (the least lateness of its blocks in each quarter second, against the clock; 20 ms or more) and the
  sounds pass over as much: each is where it would have been, ends when it would have, and its markers
  all come. (Without that they all played on late: twice as many voices at once, so longer mixes and the
  next dropout, until the scene went quiet. A 2017.4 game's storm on an RG40XX H: 0.28 s of sound a second.)
  The packets passed over are not decoded. An output that the lockstep checker paces, `wwrender` and
  the tests are on no clock: nothing is passed over there.
- **Kept decoders**: 32 Ogg Vorbis decoders of ended sounds (160 - 190 KB each) wait for the same media
  to play again. Opening one anew reads the codebooks, the work of decoding some 8000 frames: in that
  storm, 25 sounds a second, 7.6 a second were opened anew with 8 kept, 1.2 with 32.
- **Not in step 1**: effects (inserts, aux sends), HDR, 3D panning, the attenuations' other curves
  (aux sends, filters, spread) and cones, LPF / HPF, transition segments and beat-synced transitions, crossfades between a continuous
  container's children, per-object sequence positions (they are global), RTPC values per game object
  or playing ID (every value is global), switch groups driven by RTPCs, clip automation, ducking.

**Its cost** (`wwrender --bench`, Gungeon's banks, 60 events/s on 128 game objects with the dungeon
music and a state change every 20 s, CPU per second of audio, the RG34XX-SP's Cortex-A53 at
schedutil, 2026-11-02): 64 voices 7.9 % of one core, 48 voices (the default) 5.3 %, 32 voices 3.7 %,
48 voices at `UA_AUDIO_RATE=24000` 4.1 %; the music alone 1.2 % (stb_vorbis, stereo 44.1 kHz); the
game's calls into the player 0.3 %. Ogg Vorbis voices cost the most (some 0.5 % each): at 30
events/s the voices live longer and more of them are Vorbis, 6.5 % at 48 voices. The same mix
through Wwise's own x86 engine under box64 took some 80 %. A 1 GB port can trade voices for CPU
with `UA_WWISE_VOICES`.

**Watching it.** Every `UA_WWISE_STATS` seconds (60; 0: off) one log line: `[wwise] player, last 60 s:
3612 events (3401 played), 5210 voices started, 41 now (peak 48, 12 dropped at the cap of 48), 1
music, mix 2.31 % of a core (longest block 4.2 ms), calls 0.40 %, 60.0 s mixed at 48000 Hz` (the mix's own
thread CPU time and the game's calls into the player, per second of wall time; `, 0.6 s lost by the output`
after a dropout). A longest block near the output's buffer (two blocks, 21 ms; `ANDROID_SLES_SAMPLES`)
is a dropout soon. `UA_WWISE_CAPTURE=<file.wav>`
writes the player's own mix (without the game's other sound) to a 16-bit stereo WAV for
`UA_WWISE_CAPTURE_SECS` (120) seconds: a check without speakers.

**Offline.** `wwrender` (built with ua_host: `host/out/wwrender`, `host/out/arm64/wwrender`) plays
banks without a game or a sound device, as fast as it can, into a WAV file: `wwrender -o out.wav
<data dir> <script>` with lines `<seconds> post <event> [game object]`, `state <group> <value>`,
`switch <group> <value> [obj]`, `rtpc <name> <value>`, `bank <name>`, `stop <obj>`, `stopall`, `end`
(names hashed as Wwise does, or `#<id>`); `wwrender --bench [-s secs] [-e events/s] [-m music event]
[-t state event,...] [-T secs] [-o out.wav] <data dir> <events.txt>` plays a mix like the earlier
Wwise bench's (its event list: category, name, effects flag) on 128 game objects with the music and
its state changes, and prints the player's CPU per second of audio.

Tests: `runtime/host/test/wwplay_test.sh` (natively in `ua-build-arm64`): `test_wwplay`, a
made-up bank written by the test (PCM, IMA ADPCM from its own encoder, a synthetic Ogg Vorbis tone in
`test/data`): lengths, levels and decoding of each codec, resampling, loops, delays, pitch, limits,
stop / pause / resume, scopes and exceptions, bus and mixer volumes, states, RTPC curves (dB scaling,
defaults), delayed actions, every container, the music (playlist order and loop, entry and exit
cues, a state change at the exit cue and at once by a rule, clips looped and trimmed, a lone segment),
`ExecuteActionOnEvent`, the voice cap, the master limiter, markers (when, in order, before the end;
every pass of a loop; none without `AK_Marker` or past a stop), an output that ran dry (the sounds where
they would have been, their markers, their ends; nothing lost in bursts, a late block, a suspension), the
kept decoders; then `wwrender` renders a script of the same bank to a WAV.
`test_plugins wwise` with the test backend checks the stand-in's side: a marker the backend sends reaches
the callback queue before the end of the event, with its fields; a type the game did not ask for is dropped.

## HTTPS

**Unity 2018.4 and later** verify certificates in libunity (unitytls on mbedTLS: UnityWebRequest's
native transport from 2019.4, and Mono's TLS for `HttpWebRequest`/`SslStream` of .NET 4.x games).
On Android unitytls takes its trust anchors from Java:

```
TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm()).init((KeyStore) null)
  .getTrustManagers()[0]  (an X509TrustManager)  .getAcceptedIssuers()  ->  X509Certificate[]
  each .getEncoded()  ->  DER, into mbedTLS's CA chain
```

and checks the server's chain, validity and host name itself. runtime/jni/up_tls.c gives these
classes over the handheld's CA bundle: `UA_CA_BUNDLE`, `SSL_CERT_FILE`, then the bundle files of
Linux distributions (`/etc/ssl/certs/ca-certificates.crt`, `/etc/pki/tls/certs/ca-bundle.crt`,
`/etc/ssl/ca-bundle.pem`, `/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem`, `/etc/ssl/cert.pem`,
`/etc/ssl/cacert.pem`, ...), then the certificates in `SSL_CERT_DIR`, `/etc/ssl/certs`,
`/system/etc/security/cacerts`. PEM blocks (`CERTIFICATE`, and OpenSSL's `TRUSTED CERTIFICATE` with
its trust settings cut off) become DER; duplicates are dropped. The trust decisions are Android's:
only these system anchors (Android apps since API 24 ignore user-added CAs; there are none here),
and the verification is mbedTLS's inside libunity. With no bundle the anchor list is empty, logged
once, and every HTTPS request fails its certificate check: nothing is accepted unverified.
`X509TrustManager.checkServerTrusted` (which libunity does not call) refuses rather than accepts.
`KeyStore.getInstance("AndroidCAStore")` lists the same certificates.

Test (`runtime/jni/test/tls_test.sh`, a Docker image with Debian's mbedTLS, openssl and Python): a
self-made CA, two local HTTPS servers; a client on mbedTLS (as unitytls) gets its anchors through
JNI exactly as libunity does. It must verify the server of the test CA and read the page, and refuse
the same server under another host name (CN mismatch), a server whose certificate comes from an
unknown CA (not trusted), and every server when there is no bundle; a Debian ca-certificates bundle
(150 certificates) round-trips too, DER equal to openssl's.

**Unity 2017.4 - 2018.4 UnityWebRequest/WWW** go through Unity's Java class
`com.unity3d.player.UnityWebRequest` (HttpURLConnection on a phone; runtime/jni/up_http.c here). By
default every request fails at once as on a phone without a network (UnknownHostException, error 7),
which is what these versions did in this runtime before; Cuphead (2017.4) keeps that.
Decision: real HTTP(S) is worth having as an option, because the transport is small and the same
trust store serves it, but not as the default: the handhelds' 32-bit userlands may lack libcurl, and
the requests the corpus games of these versions make (analytics, news feeds) change nothing when
they fail. `UA_HTTP=1` makes real requests through the system's libcurl (`libcurl.so.4` or
`libcurl-gnutls.so.4`, by dlopen), driving libunity's natives in the order Unity's Java class does
(the body through `uploadCallback`, `responseCodeCallback`, `headerCallback("Status", <status
line>)` and each header, `contentLengthCallback`, `downloadCallback` per block of at most 128 KiB,
`errorCallback` with the Java side's codes: unknown host 7, malformed URL 5, protocol 4, timeout 14,
TLS 16, other I/O 12). Redirects are left to Unity (as `setInstanceFollowRedirects(false)`), the
request's timeout applies, certificates and host names are checked by libcurl against up_tls.c's
bundle. Not provided: a game's own `CertificateHandler` (2018.4) is not consulted (the system's
checks still apply: nothing is accepted that they refuse), and there is no cookie store between
requests. Tested against local HTTP/HTTPS servers (`tls_test.sh`: GET, HEAD, POST with a body, a
300000-byte body, a download stopped by Unity, the test CA, an unknown CA, a wrong host name, an
unknown host, a malformed URL, and the default without `UA_HTTP`).

## Corpus results (emulated rig)

See the compat table (docs/compat/README.md, "Plugins and services").

## Converter plugins (a port's own conversion steps)

Not the game's native libraries: a port's own steps for `pmu convert` (`files.plugins` in
port.toml; the setup passes each as `--plugin`). Three kinds:

| kind | file | runs on | the release ships |
|---|---|---|---|
| field edits | a `.json` file (below) | the setup's pmu and the Python alike (`steps/edits.rs`, `convert/pmunity/edits.py`) | pmu, no Python |
| built into pmu | `animclips.py` (portmaster-cuphead's) | pmu by the file's name (`plugin()` in `setup-rs/crates/convert/src/steps/mod.rs`, `PMU_PLUGINS` in port.py) | pmu, no Python |
| Python | any other `.py` with `STEPS = {name: function(job)}` | the Python only (the job's API, in the converter's process) | the setup's Python and the converter |

Most of what a port changes in the data is a field of an object (a quality level, a camera's
MSAA, a light, an audio setting, a material's keyword): a JSON plugin says which, without code.
pmu runs it (`setup-rs/crates/convert/src/steps/edits.rs`; checked against the retired Python
converter on made-up data and three corpus games, docs/rust-setup.md), and a JSON plugin never runs
anything, so it is the kind to use where it does the job. A Python plugin no longer runs: the
setup's Python is retired (2026-11-27) and `pmu port package` refuses a port whose convert needs
one. Port it into a JSON plugin, or into pmu (as animclips was: its step in
`setup-rs/crates/convert/src/steps/<name>.rs`, its output checked on the game's data).

### A JSON plugin

```json
{"about": "my game's tweaks (not read)",
 "steps": {
  "tweaks": [
   {"file": "globalgamemanagers", "class": "QualitySettings", "set": {"m_CurrentQuality": 0}},
   {"file": "*", "class": "Camera", "set": {"m_AllowMSAA": false, "far clip plane": 500}},
   {"file": "level[0-9]*", "class": "Light", "name": "Sun*", "set": {"m_Shadows.m_Type": 0}},
   {"file": "sharedassets*.assets", "class": "Material", "name": "Water",
    "set": {"m_SavedProperties.m_Floats.2.1": 0.25}}]}}
```

port.toml: `files.plugins = ["tweaks.json"]` and the step in the convert section's
`steps` (e.g. `["shaders", "settings", "audio", "quality", "tweaks"]`), as for a Python plugin.

- `steps`: named steps, each a list of edits; they run where `--steps` or the config's `steps`
  names them (a name of a built-in step replaces it).
- An edit: `file`, a glob over the data files' paths relative to the data folder (`/`
  separated; fnmatch's, case-sensitive: `*` any run of characters including `/`, `?` one,
  `[seq]`, `[!seq]`); `class`, the object's class as UnityPy names it (`QualitySettings`,
  `Material`, `Light`, `Camera`, `AudioClip`, `Shader`, ...); `name` (optional), a glob over the
  object's `m_Name`; `set`, field paths and their new values.
- A field path: field names joined with `.`; a decimal number indexes a list (0 / 1 the key /
  value of a map entry, such as a material's `m_Floats`). Field names are the type tree's (as
  UnityPy's `read_typetree` gives them; `pmu` has no dump of its own: UnityPy's
  `o.read_typetree()` in a Python shell shows them).
- A value: `true` / `false` for a bool, an integer for an integer field (its width is the field's:
  a value past it is an error), a number for a float, a string for a string. Structs, lists and
  byte arrays are not replaced whole.
- Refused: `MonoBehaviour` (its script's fields need the game's assemblies' type trees: a Python
  plugin, or a step built into pmu), a path that is not there, a value of another kind. The
  setup stops with the plugin, step, file, object (path id) and field in the message (status 1).
- Files the glob matches that are not Unity files (streams, configs) and bundles of several
  serialized files (scene bundles) are left out; a file with an edited object is written again,
  each file is journaled (an interrupted setup goes on), the log has one line a file and the
  step's total.
