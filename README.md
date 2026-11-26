# Steam API bridge

This directory contains an optional compatibility layer that lets a macOS
Steam game running inside Darling use the **Linux host's running Steam client**.
It is the Darling counterpart to the idea behind Proton's `lsteamclient`, but it
is an independent implementation and does not contain Proton or Valve code.

## What it is, and what it is not

```
guest Mach-O process
    libsteam_api.dylib  (Darling shim, exports the Steamworks C ABI)
              |  Unix-domain socket
              v
    darling-steam-bridge (native Linux helper)
              |  dlopen()
              v
    host steamclient.so  (owned by the running Linux Steam client)
```

The shim owns all guest-visible objects: interface proxies, vtables, callback
registration and callback dispatch. Only serialized data crosses the boundary;
no guest function pointer or Mach-O vtable address is ever passed to Linux.

It is **not** a Steam emulator and it does not bypass Steam ownership checks.
A running Linux Steam client, a valid App ID and a licensed account are still
required. It also does not attempt to reimplement macOS Steam's Mach IPC: the
game never loads Valve's macOS `libsteam_api.dylib` or `steamclient.dylib`.

This is an initial, deliberately bounded implementation. See
[Limitations](#limitations) before assuming a given game will work.

## Repository layout

This repository is designed to be used as a Darling submodule:

```
darling/   guest libsteam_api.dylib sources, shared wire protocol, generator
host/      native Linux helper (darling-steam-bridge)
tests/     host-side CTest suite and source-consistency checks
```

When added as `src/external/darling-steam-bridge`, Darling builds `darling/`
as the Mach-O dylib and `host/` as the native helper. The root `CMakeLists.txt`
also supports a standalone host-side build, which is useful for running the
tests without a Darling checkout:

```
cmake -S . -B build
cmake --build build
ctest --test-dir build -R steam_ --output-on-failure
```

There are no new external dependencies.

Regenerate the vtable trampolines after changing `VtableSlots` or the argument
counts in `darling/include/DarlingSteam/wire.h`:

```
python3 darling/tools/gen_trampolines.py
python3 darling/tools/gen_trampolines.py --check   # CI/idempotence check
```

## Using it

Start the helper on the host. It prints the guest-visible socket path:

```
$ darling-steam-bridge > /tmp/steam-bridge.env 2>&1 &
$ cat /tmp/steam-bridge.env
STEAM_BRIDGE_SOCKET=/Volumes/SystemRoot/tmp/darling-steam-bridge-1000.sock
```

Then pass that path into the guest through the launcher (Darling forwards host
environment variables into the container):

```
$ eval "$(grep '^STEAM_BRIDGE_SOCKET=' /tmp/steam-bridge.env)"
$ DARLING_STEAM_BRIDGE_SOCKET=$STEAM_BRIDGE_SOCKET \
  SteamAppId=480 \
  darling shell /Volumes/SystemRoot/path/to/game
```

By default the helper creates `$XDG_RUNTIME_DIR/darling-steam-bridge.sock` when
that variable is set, otherwise `/tmp/darling-steam-bridge-<uid>.sock`. The
printed path uses Darling's `/Volumes/SystemRoot` prefix so the guest resolves
it to the same real host file. Use `--socket /path/to/socket` to choose a
different location; keep the path short enough for `sockaddr_un` (104 bytes in
the guest).

The helper finds the host library through
`STEAM_COMPAT_CLIENT_INSTALL_PATH/steamclient.so`, then
`~/.steam/sdk64/steamclient.so`, then the dynamic loader search path. Use
`--steam /path/to/steamclient.so` to override this.

The guest shim is used when the game loads `/usr/lib/libsteam_api.dylib`, which
is where Darling installs it. Games that bundle their own macOS
`libsteam_api.dylib` need that bundle replaced with a symlink to the Darling
one; that is outside the scope of this component.

## Implemented surface

- `SteamAPI_Init`, `SteamAPI_InitSafe`, `SteamAPI_InitFlat`,
  `SteamInternal_SteamAPI_Init`, `SteamAPI_Shutdown`, `SteamAPI_IsSteamRunning`
- `SteamInternal_CreateInterface`, `SteamInternal_ContextInit`,
  `SteamInternal_FindOrCreateUserInterface`, `CreateInterface`
- `SteamAPI_GetHSteamPipe`, `SteamAPI_GetHSteamUser`
- `SteamAPI_RunCallbacks`, manual dispatch entry points, callback and call
  result registration
- Generic forwarding for all vtable slots of any interface the host
  `CreateInterface` can return
- Versioned accessor exports such as `SteamAPI_SteamUser_v023` and
  `SteamAPI_SteamApps_v009`
- A bounded but useful set of `SteamAPI_ISteamXxx_*` flat exports for
  `ISteamClient`, `ISteamUser`, `ISteamFriends`, `ISteamUtils`, `ISteamApps`,
  `ISteamUserStats`, `ISteamGameServer` and `ISteamGameServerStats`
- Typed marshalling for flat methods taking strings, byte buffers or pointer
  outputs: guest addresses are replaced with host allocations, and returned
  strings/interfaces are copied back into guest-owned proxies
- Callback and API-call-result delivery via the host's `Steam_BGetCallback`,
  `Steam_GetAPICallResult` and `Steam_FreeLastCallback`
- Game server initialization/shutdown through
  `SteamInternal_GameServer_Init_V2`, with separate game server pipe/user
  handles and callback routing for callbacks registered with
  `STEAM_GAMESERVER_CALLBACK`

`SteamInternal_SteamAPI_Init` checks the interface version list supplied by the
game's headers against the host's `Steam_IsKnownInterface` and reports the
documented `VersionMismatch` result when a version is unknown. Host libraries
that do not export `Steam_IsKnownInterface` are treated as accepting all
requested versions; `CreateInterface` still decides whether an interface is
actually available.

## Limitations

These are known gaps. The one compatibility fallback (a host library without
`Steam_IsKnownInterface`) is described above:

- **Interface version skew.** The generic forwarder replays the same vtable
  slot on the host. It does not translate between SDK versions whose vtable
  layouts differ. If the requested interface version is not exported by the
  host, `SteamInternal_SteamAPI_Init` returns `VersionMismatch`.
- **Generic forwarding is scalar-only.** The generated trampolines forward
  integer/pointer and floating-point words. They are correct for scalar
  returns on x86_64 (SysV), arm64 (AAPCS64) and i386: on i386 the compiler
  passes the hidden `GenericResult` return pointer automatically. Methods
  returning aggregates by value, variadic methods, and methods relying on RTTI
  (`dynamic_cast`/`typeid`) are not covered. Pointer arguments on the generic
  path are still passed as raw words, so use the typed flat wrappers for
  methods that take or return memory.
- **Flat C exports are a bounded subset.** Versioned accessors and the most
  common `ISteamClient`, `ISteamUser`, `ISteamFriends`, `ISteamUtils`,
  `ISteamApps`, `ISteamUserStats`, `ISteamGameServer` and
  `ISteamGameServerStats` methods are provided. Games importing other flat
  entry points will still fail to load. Extending them should be mechanical
  and derived from public SDK declarations, not application-specific.
- **Callback payload compatibility is version-dependent.** Payloads are copied
  byte-for-byte. The envelope uses the SDK's 4-byte `VALVE_CALLBACK_PACK_SMALL`
  layout on Linux/macOS/FreeBSD; `steam_callback_layout` pins its offsets. The
  guest and host must still use SDK versions with matching callback struct
  layouts. Callbacks whose layouts differ need an explicit converter.
- **Overlay integration** is limited to delivering `GameOverlayActivated_t`
  like any other callback. No window-system or input-event integration is done.
- **RestartAppIfNecessary** always returns false ("continue running"), which is
  the documented result when the App ID is known through `SteamAppId` or
  `steam_appid.txt`. The shim never relaunches the process.

The helper is a native Linux process, so a 32-bit (i386) guest still talks to
the host's normal 64-bit `steamclient.so`; this matches the split used by
Proton's Wow64 setup. The guest dylib is built as a fat image containing both
x86_64 and i386 slices.

## Security

The helper binds a filesystem Unix socket owned by the invoking user with mode
0600; it sets a restrictive umask before `bind()` so the socket is never
created with group or other access, then pins the mode with `fchmod()`. There
is no TCP listener and no shared secret in the protocol. A stale socket path is
replaced only if it is already a socket owned by that user.

Any process that can open the socket can drive the host Steam client through
the helper, so use a private directory if other users on the machine are not
trusted. There is no encryption: the threat model is other local processes,
not network observers.

## Tests

Host-side tests use a mock `steamclient.so` and need no Steam installation:

```
cmake -S . -B build
cmake --build build
ctest --test-dir build -R steam_ --output-on-failure
```

- `steam_exports` checks that `darling/steam_api.exp` matches the C ABI
  implemented by the guest sources.
- `steam_trampolines` checks that the generated table is up to date.
- `steam_slots` pins the vtable indices used by the hand-written flat wrappers,
  including the slots occupied by `STEAM_PRIVATE_API` members.
- `steam_wire` covers the codec, malformed headers, truncated payloads and the
  buffer/string marshalling format.
- `steam_callback_layout` pins `VALVE_CALLBACK_PACK_SMALL`, representative
  callback struct layouts and byte-for-byte payload delivery.
- `steam_bridge` covers interface creation, vtable replay (including a
  floating-point return), buffer/string/interface marshalling, callbacks and
  their user handles, call results, version checks (including a mock without
  `Steam_IsKnownInterface`), game server init/status/callbacks and malformed
  requests.

To check that the guest sources still compile as 32-bit code, from a Darling
checkout:

```
clang++ -m32 -std=c++17 -D_LIBCPP_DISABLE_AVAILABILITY -fsyntax-only \
  -Isrc/external/darling-steam-bridge/darling/include \
  -Isrc/external/libcxx/include \
  -Isrc/external/libcxxabi/include \
  src/external/darling-steam-bridge/darling/src/*.cpp
```

A guest-side failure-path test is in `tests/src/steam_api_guest.c`. Build it
with `guest-cc.sh` from the Darling skills repository and run it with `darling
shell`; it unsets the bridge variable and verifies that init fails cleanly
without a helper.
