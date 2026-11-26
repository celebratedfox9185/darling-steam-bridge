/*
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Darling contributors
 *
 * Darling is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Darling is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

// A minimal stand-in for the host's steamclient.so.  It exposes only the
// low-level entry points the bridge uses and a synthetic vtable whose slots
// have known results, so the RPC path can be tested without Steam running.

#include "DarlingSteam/wire.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>

namespace
{
using DarlingSteam::GenericResult;

// Match the public CallbackMsg_t packing used by the real client so this mock
// cannot hide a layout mismatch in the helper.
#pragma pack(push, 4)
struct CallbackMessage
{
    int user;
    int callback;
    uint8_t *param;
    int size;
};
#pragma pack(pop)

GenericResult createSteamPipe(void *, uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, double, double, double,
                              double, double, double, double, double)
{
    return {42, 0.0};
}

GenericResult connectToGlobalUser(void *, uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, double, double, double,
                                  double, double, double, double, double)
{
    return {7, 0.0};
}

GenericResult echo(void *, uint64_t a1, uint64_t, uint64_t, uint64_t,
                   uint64_t, uint64_t, uint64_t, double f1, double, double,
                   double, double, double, double, double)
{
    return {a1 + 1, f1 + 1.0};
}

GenericResult bufferEcho(void *, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t,
                         uint64_t, uint64_t, uint64_t, double, double, double,
                         double, double, double, double, double)
{
    auto *input = reinterpret_cast<const char *>(static_cast<uintptr_t>(a1));
    auto *output = reinterpret_cast<char *>(static_cast<uintptr_t>(a2));
    auto *inOut = reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(a3));
    size_t length = std::strlen(input) + 1;
    std::memcpy(output, input, length);
    inOut[0] ^= 0xff;
    return {length, 0.0};
}

GenericResult stringReturn(void *, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, double, double, double,
                           double, double, double, double, double)
{
    static const char name[] = "SteamName";
    return {reinterpret_cast<uintptr_t>(name), 0.0};
}

struct FakeInterface
{
    void **vt;
};

FakeInterface fakeInterface{nullptr};

GenericResult interfaceReturn(void *, uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, double, double, double,
                              double, double, double, double, double)
{
    return {reinterpret_cast<uintptr_t>(&fakeInterface), 0.0};
}

void *vtable[] = {
    reinterpret_cast<void *>(&createSteamPipe),
    nullptr,
    reinterpret_cast<void *>(&connectToGlobalUser),
    nullptr,
    nullptr,
    nullptr,
    reinterpret_cast<void *>(&echo),
    reinterpret_cast<void *>(&bufferEcho),
    reinterpret_cast<void *>(&stringReturn),
    reinterpret_cast<void *>(&interfaceReturn),
};

void initializeFakeInterface()
{
    fakeInterface.vt = &vtable[0];
}

struct InterfaceInitializer
{
    InterfaceInitializer() { initializeFakeInterface(); }
} interfaceInitializer;

std::unordered_map<int, int> callbackCounts;
bool gameServerActive = false;
} // namespace

extern "C"
{
void *CreateInterface(const char *name, int *returnCode)
{
    if (returnCode != nullptr)
        *returnCode = 0;
    if (name != nullptr && (std::string(name) == "SteamClient017" ||
                            std::string(name) == "SteamGameServer015"))
        return &fakeInterface;
    return nullptr;
}

bool Steam_BGetCallback(int pipe, void *message, int *)
{
    auto *callback = static_cast<CallbackMessage *>(message);
    if (callback == nullptr || callback->param == nullptr || callback->size < 4)
        return false;
    if (callbackCounts[pipe]++ != 0)
        return false;
    callback->user = pipe == 99 ? 98 : 7;
    callback->callback = pipe == 99 ? 200 : 100;
    callback->param[0] = 0xaa;
    callback->param[1] = 0xbb;
    callback->param[2] = 0xcc;
    callback->param[3] = 0xdd;
    if (pipe == 99 && callback->size >= 8)
    {
        callback->param[4] = 0x11;
        callback->param[5] = 0x22;
        callback->param[6] = 0x33;
        callback->param[7] = 0x44;
        callback->size = 8;
    }
    else
        callback->size = 4;
    return true;
}

bool Steam_FreeLastCallback(int)
{
    return true;
}

bool Steam_GetAPICallResult(int, uint64_t, void *callback, int size, int, bool *failed)
{
    if (callback == nullptr || size < 8)
        return false;
    auto *bytes = static_cast<uint8_t *>(callback);
    for (int i = 0; i < 8; ++i)
        bytes[i] = static_cast<uint8_t>(0x10 + i);
    if (failed != nullptr)
        *failed = false;
    return true;
}

#ifndef DARLING_TEST_NO_IS_KNOWN_INTERFACE
bool Steam_IsKnownInterface(const char *name)
{
    return name != nullptr && (std::string(name) == "SteamClient017" ||
                               std::string(name) == "SteamGameServer015");
}
#endif

int SteamInternal_GameServer_Init_V2(uint32_t, uint16_t, uint16_t, uint32_t mode,
                                     const char *version, const char *interfaceVersions,
                                     char *errorMessage)
{
    if (version == nullptr || interfaceVersions == nullptr || *interfaceVersions == '\0')
        return 2;
    size_t listLength = 0;
    while (interfaceVersions[listLength] != '\0' || interfaceVersions[listLength + 1] != '\0')
        ++listLength;
    std::string list(interfaceVersions, listLength + 2);
    if (list.find("SteamGameServer015") == std::string::npos)
        return 2;
    if (std::string(version) == "bad")
    {
        if (errorMessage != nullptr)
            std::strncpy(errorMessage, "mock init failure", 1023);
        return 3;
    }
    gameServerActive = mode == 3;
    return 0;
}

uint64_t SteamGameServer_GetHSteamPipe()
{
    return gameServerActive ? 99 : 0;
}

uint64_t SteamGameServer_GetHSteamUser()
{
    return gameServerActive ? 98 : 0;
}

void SteamGameServer_Shutdown()
{
    gameServerActive = false;
}

bool SteamGameServer_BSecure()
{
    return gameServerActive;
}

uint64_t SteamGameServer_GetSteamID()
{
    return gameServerActive ? 0x1234567890abcdefULL : 0;
}
}
