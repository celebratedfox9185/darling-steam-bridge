/*
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Darling contributors
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your option)
 * any later version.
 *
 * The layouts below are transcribed from the public Steamworks headers
 * (steamclientpublic.h, steam_api_internal.h, isteamuserstats.h and
 * isteamfriends.h).  No SDK code is shipped.
 */

#include "DarlingSteam/wire.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>

namespace
{
int failures = 0;

#define CHECK(condition)                                                                    \
    do                                                                                      \
    {                                                                                       \
        if (!(condition))                                                                    \
        {                                                                                    \
            std::cerr << "FAIL line " << __LINE__ << ": " #condition << '\n';                 \
            ++failures;                                                                      \
        }                                                                                    \
    } while (false)

// The public SDK selects VALVE_CALLBACK_PACK_SMALL on Linux, macOS and FreeBSD,
// for both 32-bit and 64-bit builds.  Its own compile-time check pins the
// sentinel size to 24 bytes.  This is the layout the host client uses and the
// layout the guest shim must present to Mach-O callers.
#pragma pack(push, 4)
struct ValvePackingSentinel
{
    uint32_t u32;
    uint64_t u64;
    uint16_t u16;
    double d;
};

struct CallbackMessage
{
    int user;
    int callback;
    uint8_t *param;
    int size;
};

// UserStatsReceived_t from the public SDK.
struct UserStatsReceived
{
    uint64_t gameId;
    int result;
    uint64_t steamId;
};

// GameOverlayActivated_t from the public SDK.
struct GameOverlayActivated
{
    uint8_t active;
    bool userInitiated;
    uint32_t appId;
    uint32_t overlayPid;
};

// A representative padding case: with pack(4) the three bytes between `active`
// and `value` are part of the ABI, so byte-for-byte copying must retain them.
struct PaddedCallback
{
    uint8_t active;
    uint64_t value;
};
#pragma pack(pop)

static_assert(sizeof(ValvePackingSentinel) == 24, "callbacks are not packed with 4 bytes");
static_assert(offsetof(CallbackMessage, user) == 0, "unexpected CallbackMsg_t user offset");
static_assert(offsetof(CallbackMessage, callback) == 4, "unexpected CallbackMsg_t id offset");
static_assert(offsetof(CallbackMessage, param) == 8, "unexpected CallbackMsg_t data offset");
static_assert(offsetof(CallbackMessage, size) == 16, "unexpected CallbackMsg_t size offset");
static_assert(sizeof(CallbackMessage) == 20, "unexpected CallbackMsg_t size");
static_assert(sizeof(UserStatsReceived) == 20, "unexpected UserStatsReceived_t layout");
static_assert(offsetof(UserStatsReceived, steamId) == 12, "unexpected SteamID offset");
static_assert(sizeof(GameOverlayActivated) == 12, "unexpected GameOverlayActivated_t layout");
static_assert(offsetof(PaddedCallback, value) == 4, "unexpected callback padding");
static_assert(sizeof(PaddedCallback) == 12, "unexpected padded callback size");

// The natural 64-bit layout would be different; keeping this assertion here
// makes it obvious why the bridge cannot rely on the compiler default.
struct NaturalUserStatsReceived
{
    uint64_t gameId;
    int result;
    uint64_t steamId;
};
static_assert(sizeof(NaturalUserStatsReceived) == 24, "unexpected native alignment");

} // namespace

int main()
{
    using namespace DarlingSteam::Wire;

    // The helper sends the callback payload as a single blob; the guest copies
    // it into dispatchCallback/CallbackMsg_t without reinterpreting fields.
    // Verify that this round trip preserves every byte, including padding.
    PaddedCallback source{};
    std::memset(&source, 0xcc, sizeof(source));
    source.active = 1;
    source.value = 0x1122334455667788ULL;

    Encoder encoder;
    encoder.putBlob(&source, sizeof(source));
    Bytes wireBytes = encoder.bytes();
    CHECK(wireBytes.size() == 4 + sizeof(source));

    Decoder decoder(wireBytes.data(), wireBytes.size());
    Bytes received;
    CHECK(decoder.getBlob(received));
    CHECK(decoder.valid());
    CHECK(received.size() == sizeof(source));
    if (received.size() == sizeof(source))
        CHECK(std::memcmp(received.data(), &source, sizeof(source)) == 0);

    UserStatsReceived stats{};
    stats.gameId = 0x0102030405060708ULL;
    stats.result = 7;
    stats.steamId = 0x8877665544332211ULL;
    Encoder statsEncoder;
    statsEncoder.putBlob(&stats, sizeof(stats));
    Bytes statsWire = statsEncoder.bytes();
    Decoder statsDecoder(statsWire.data(), statsWire.size());
    Bytes statsBytes;
    CHECK(statsDecoder.getBlob(statsBytes));
    CHECK(statsBytes.size() == sizeof(UserStatsReceived));
    if (statsBytes.size() == sizeof(UserStatsReceived))
    {
        UserStatsReceived copy{};
        std::memcpy(&copy, statsBytes.data(), sizeof(copy));
        CHECK(copy.gameId == stats.gameId);
        CHECK(copy.result == stats.result);
        CHECK(copy.steamId == stats.steamId);
    }

    // The manual dispatch envelope is packed the same way on both sides of the
    // wire.  With pack(4) its fields are at 0, 4, 8 and 16 and the struct is 20
    // bytes; without packing the compiler would make it 24 bytes.
    alignas(CallbackMessage) uint8_t message[sizeof(CallbackMessage)]{};
    auto *header = reinterpret_cast<CallbackMessage *>(message);
    header->user = 7;
    header->callback = 100;
    header->param = received.data();
    header->size = static_cast<int>(received.size());
    CHECK(message[16] == static_cast<uint8_t>(received.size()));
    CHECK(message[17] == 0 && message[18] == 0 && message[19] == 0);

    if (failures != 0)
        return 1;
    std::cout << "steam_callback_layout: PASS\n";
    return 0;
}
