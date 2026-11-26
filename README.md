# Steam API bridge

This directory contains an optional compatibility layer that lets a macOS
Steam game running inside Darling use the **Linux host's running Steam client**.
It is the Darling counterpart to the idea behind Proton's `lsteamclient`, but it
is an independent implementation and does not contain Proton or Valve code.

## What it is, and what it is not

```
guest Mach-O process
    libsteam_api.dylib  (Darling shim, exports the Steamworks C ABI)
             |  loopback TCP + 64-bit token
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

Start the helper on the host. It prints the values the guest needs:

```
$ darling-steam-bridge --port 27105 > /tmp/steam-bridge.env 2>&1 &
$ cat /tmp/steam-bridge.env
STEAM_BRIDGE_TOKEN=0x0123456789abcdef
STEAM_BRIDGE_PORT=27105
```

Then pass them into the guest through the launcher (Darling forwards host
environment variables into the container):

```
$ eval "$(grep '^STEAM_BRIDGE_' /tmp/steam-bridge.env)"
$ DARLING_STEAM_BRIDGE=127.0.0.1:$STEAM_BRIDGE_PORT \
  DARLING_STEAM_BRIDGE_TOKEN=$STEAM_BRIDGE_TOKEN \
  SteamAppId=480 \
  darling shell /Volumes/SystemRoot/path/to/game
```

`--port 0` asks the host for an ephemeral port; read the actual value from
`STEAM_BRIDGE_PORT`. The helper finds the host library through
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
  `ISteamClient`, `ISteamUser`, `ISteamFriends`, `ISteamUtils`, `ISteamApps` and
  `ISteamUserStats`
- Typed marshalling for flat methods taking strings, byte buffers or pointer
  outputs: guest addresses are replaced with host allocations, and returned
  strings/interfaces are copied back into guest-owned proxies
- Callback and API-call-result delivery via the host's `Steam_BGetCallback`,
  `Steam_GetAPICallResult` and `Steam_FreeLastCallback`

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
  `ISteamApps` and `ISteamUserStats` methods are provided. Games importing
  other flat entry points will still fail to load. Extending them should be
  mechanical and derived from public SDK declarations, not application-specific.
- **Game server interfaces** are not implemented. The handle accessors and
  `SteamInternal_FindOrCreateGameServerInterface` return zero/null rather than
  aliasing a client interface.
- **Callback payloads** are copied byte-for-byte. This assumes the macOS and
  Linux layouts agree (both LP64, eight-byte callback packing). Callbacks
  whose layout differs need an explicit converter.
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

The helper listens only on `127.0.0.1` and requires the 64-bit token on every
request. The token is generated from `/dev/urandom` and printed once at start.
Any local process that learns the token can drive the host Steam client through
the helper, so do not hand it to untrusted guests. There is no encryption: the
threat model is other *local* processes, not network observers.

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
- `steam_bridge` covers interface creation, vtable replay (including a
  floating-point return), buffer/string/interface marshalling, callbacks and
  their user handles, call results, version checks (including a mock without
  `Steam_IsKnownInterface`), bad tokens and malformed requests.

To check that the guest sources still compile as 32-bit code, from a Darling
checkout:

```
clang++ -m32 -std=c++17 -D_LIBCPP_DISABLE_AVAILABILITY -fsyntax-only \
  -Idarling/include \
  -I../src/external/libcxx/include \
  -I../src/external/libcxxabi/include \
  darling/src/*.cpp
```

A guest-side failure-path test is in `tests/src/steam_api_guest.c`. Build it
with `guest-cc.sh` from the Darling skills repository and run it with `darling
shell`; it unsets the bridge variables and verifies that init fails cleanly
without a helper.

## Provenance

- Public Steamworks SDK headers (mirror: `rlabrecque/SteamworksSDK`) were used
  only to confirm exported names, callback identifiers, interface versions and
  public structure layouts. No SDK header, implementation or binary is shipped
  here.
- Proton's `lsteamclient` was reviewed at an architectural level to understand
  the guest/host split. No Proton or Wine code, generated files, comments or
  test fixtures were copied.
- Darling issue #2195 supplied the motivating failure report; no third-party
  application was disassembled or inspected for this change.
- No Apple binary, restricted source, disassembly or leaked material was used.
- New dependencies: none.
