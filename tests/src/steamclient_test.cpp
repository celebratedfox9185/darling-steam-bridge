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

namespace
{
using DarlingSteam::GenericResult;

struct CallbackMessage
{
    int user;
    int callback;
    uint8_t *param;
    int size;
};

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

int callbackCount = 0;
} // namespace

extern "C"
{
void *CreateInterface(const char *name, int *returnCode)
{
    if (returnCode != nullptr)
        *returnCode = 0;
    if (name != nullptr && std::string(name) == "SteamClient017")
        return &fakeInterface;
    return nullptr;
}

bool Steam_BGetCallback(int, void *message, int *)
{
    auto *callback = static_cast<CallbackMessage *>(message);
    if (callbackCount++ != 0 || callback == nullptr || callback->param == nullptr ||
        callback->size < 4)
        return false;
    callback->user = 7;
    callback->callback = 100;
    callback->param[0] = 0xaa;
    callback->param[1] = 0xbb;
    callback->param[2] = 0xcc;
    callback->param[3] = 0xdd;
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
    return name != nullptr && std::string(name) == "SteamClient017";
}
#endif
}
