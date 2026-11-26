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

#include "DarlingSteam/wire.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace
{
using DarlingSteam::Wire::Command;
using DarlingSteam::Wire::Decoder;
using DarlingSteam::Wire::Encoder;

using DarlingSteam::GenericFunction;
using DarlingSteam::GenericResult;

using CreateInterfaceFunction = void *(*)(const char *, int *);
using GetCallbackFunction = bool (*)(int, void *, int *);
using FreeCallbackFunction = bool (*)(int);
using GetCallResultFunction = bool (*)(int, uint64_t, void *, int, int, bool *);
using IsKnownInterfaceFunction = bool (*)(const char *);
using GameServerInitFunction = int (*)(uint32_t, uint16_t, uint16_t, uint32_t,
                                       const char *, const char *, char *);
using GetHandleFunction = uint64_t (*)();
using GameServerShutdownFunction = void (*)();
using GameServerSecureFunction = bool (*)();

// Linux, macOS and FreeBSD build callbacks with VALVE_CALLBACK_PACK_SMALL even
// in 64-bit processes: fields at 0, 4, 8 and 16, with a total size of 20
// rather than the natural 24 bytes.
#pragma pack(push, 4)
struct CallbackMessage
{
    int user;
    int callback;
    uint8_t *param;
    int size;
};
#pragma pack(pop)
static_assert(offsetof(CallbackMessage, size) == 16, "unexpected CallbackMsg_t layout");

uint64_t doubleBits(double value)
{
    uint64_t bits;
    static_assert(sizeof(bits) == sizeof(value), "unexpected double size");
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

double bitsDouble(uint64_t bits)
{
    double value;
    static_assert(sizeof(bits) == sizeof(value), "unexpected double size");
    memcpy(&value, &bits, sizeof(value));
    return value;
}

struct SteamLibrary
{
    void *handle = nullptr;
    CreateInterfaceFunction createInterface = nullptr;
    GetCallbackFunction getCallback = nullptr;
    FreeCallbackFunction freeCallback = nullptr;
    GetCallResultFunction getCallResult = nullptr;
    IsKnownInterfaceFunction isKnownInterface = nullptr;
    GameServerInitFunction gameServerInit = nullptr;
    GetHandleFunction gameServerPipe = nullptr;
    GetHandleFunction gameServerUser = nullptr;
    GameServerShutdownFunction gameServerShutdown = nullptr;
    GameServerSecureFunction gameServerSecure = nullptr;
    GetHandleFunction gameServerSteamId = nullptr;

    ~SteamLibrary()
    {
        if (handle != nullptr)
            dlclose(handle);
    }

    bool load(const std::string &override, std::string &error)
    {
        std::vector<std::string> candidates;
        if (!override.empty())
            candidates.push_back(override);
        if (const char *installPath = getenv("STEAM_COMPAT_CLIENT_INSTALL_PATH"))
            candidates.push_back(std::string(installPath) + "/steamclient.so");
        if (const char *home = getenv("HOME"))
            candidates.push_back(std::string(home) + "/.steam/sdk64/steamclient.so");
        candidates.push_back("steamclient.so");

        for (const auto &candidate : candidates)
        {
            handle = dlopen(candidate.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (handle != nullptr)
                break;
        }
        if (handle == nullptr)
        {
            const char *message = dlerror();
            error = message != nullptr ? message : "steamclient.so not found";
            return false;
        }

        createInterface = reinterpret_cast<CreateInterfaceFunction>(dlsym(handle, "CreateInterface"));
        getCallback = reinterpret_cast<GetCallbackFunction>(dlsym(handle, "Steam_BGetCallback"));
        freeCallback = reinterpret_cast<FreeCallbackFunction>(dlsym(handle, "Steam_FreeLastCallback"));
        getCallResult = reinterpret_cast<GetCallResultFunction>(dlsym(handle, "Steam_GetAPICallResult"));
        isKnownInterface = reinterpret_cast<IsKnownInterfaceFunction>(dlsym(handle, "Steam_IsKnownInterface"));
        gameServerInit = reinterpret_cast<GameServerInitFunction>(
            dlsym(handle, "SteamInternal_GameServer_Init_V2"));
        gameServerPipe = reinterpret_cast<GetHandleFunction>(
            dlsym(handle, "SteamGameServer_GetHSteamPipe"));
        gameServerUser = reinterpret_cast<GetHandleFunction>(
            dlsym(handle, "SteamGameServer_GetHSteamUser"));
        gameServerShutdown = reinterpret_cast<GameServerShutdownFunction>(
            dlsym(handle, "SteamGameServer_Shutdown"));
        gameServerSecure = reinterpret_cast<GameServerSecureFunction>(
            dlsym(handle, "SteamGameServer_BSecure"));
        gameServerSteamId = reinterpret_cast<GetHandleFunction>(
            dlsym(handle, "SteamGameServer_GetSteamID"));
        if (createInterface == nullptr)
        {
            error = "steamclient.so does not export CreateInterface";
            return false;
        }
        return true;
    }

    bool ensureLoaded(std::string &error)
    {
        if (handle != nullptr)
            return true;
        return load("", error);
    }
};

struct Server
{
    std::mutex mutex;
    SteamLibrary steam;
    std::vector<void *> interfaces;

    void *interfaceFor(uint64_t handle)
    {
        if (handle == 0 || handle > interfaces.size())
            return nullptr;
        return interfaces[static_cast<size_t>(handle - 1)];
    }

    // The host may hand back a pointer to an interface it created internally
    // (ISteamClient::GetISteamUser, for example).  Give every such address a
    // stable handle so the guest can wrap it in a proxy instead of receiving
    // a host address it cannot dereference.  Callers hold `mutex`.
    uint64_t registerPointer(void *pointer)
    {
        if (pointer == nullptr)
            return 0;
        for (size_t i = 0; i < interfaces.size(); ++i)
            if (interfaces[i] == pointer)
                return static_cast<uint64_t>(i + 1);
        interfaces.push_back(pointer);
        return static_cast<uint64_t>(interfaces.size());
    }

    Encoder createInterface(Decoder &request, bool &ok)
    {
        Encoder response;
        ok = true;
        std::string name;
        if (!request.getString(name))
        {
            ok = false;
            return response;
        }

        std::lock_guard<std::mutex> lock(mutex);
        std::string error;
        if (!steam.ensureLoaded(error))
        {
            std::cerr << "steam-bridge: " << error << '\n';
            response.putU64(0);
            response.putU32(1);
            return response;
        }

        int status = 0;
        void *iface = steam.createInterface(name.c_str(), &status);
        if (iface == nullptr)
        {
            response.putU64(0);
            response.putU32(status != 0 ? static_cast<uint32_t>(status) : 1u);
            return response;
        }

        uint64_t handle = registerPointer(iface);
        response.putU64(handle);
        response.putU32(0);
        return response;
    }

    Encoder call(Decoder &request, bool &ok)
    {
        Encoder response;
        ok = true;
        uint64_t handle;
        uint32_t slot;
        DarlingSteam::Wire::IntegerArguments integers;
        DarlingSteam::Wire::FloatArguments floatBits;
        if (!DarlingSteam::Wire::decodeCall(request, handle, slot, integers, floatBits))
        {
            ok = false;
            return response;
        }

        std::lock_guard<std::mutex> lock(mutex);
        void *iface = interfaceFor(handle);
        if (iface == nullptr || slot >= DarlingSteam::Wire::VtableSlots)
        {
            DarlingSteam::Wire::encodeResult(response, 0, 0);
            return response;
        }

        auto vtable = *static_cast<void ***>(iface);
        auto function = reinterpret_cast<GenericFunction>(vtable[slot]);
        if (function == nullptr)
        {
            DarlingSteam::Wire::encodeResult(response, 0, 0);
            return response;
        }

        std::array<double, DarlingSteam::Wire::MaxFloatArguments> floats{};
        for (size_t i = 0; i < floats.size(); ++i)
            floats[i] = bitsDouble(floatBits[i]);

        GenericResult result = function(iface, integers[0], integers[1], integers[2], integers[3],
                                        integers[4], integers[5], integers[6],
                                        floats[0], floats[1], floats[2], floats[3],
                                        floats[4], floats[5], floats[6], floats[7]);
        DarlingSteam::Wire::encodeResult(response, result.integer, doubleBits(result.floating));
        return response;
    }

    Encoder callBuffers(Decoder &request, bool &ok)
    {
        Encoder response;
        ok = true;
        uint64_t handle = 0;
        uint32_t slot = 0;
        DarlingSteam::Wire::IntegerArguments integers{};
        DarlingSteam::Wire::FloatArguments floatBits{};
        std::array<uint8_t, DarlingSteam::Wire::MaxIntegerArguments> kinds{};
        DarlingSteam::Wire::ArgumentBuffers buffers{};
        bool returnString = false;
        bool returnInterface = false;
        if (!DarlingSteam::Wire::decodeCallBuffers(request, handle, slot, integers, floatBits,
                                                   kinds, buffers, returnString, returnInterface))
        {
            ok = false;
            return response;
        }

        std::lock_guard<std::mutex> lock(mutex);
        void *iface = interfaceFor(handle);
        if (iface == nullptr || slot >= DarlingSteam::Wire::VtableSlots)
        {
            DarlingSteam::Wire::encodeBufferResult(response, 0, 0, {}, false, {}, 0);
            return response;
        }
        auto vtable = *static_cast<void ***>(iface);
        auto function = reinterpret_cast<GenericFunction>(vtable[slot]);
        if (function == nullptr)
        {
            DarlingSteam::Wire::encodeBufferResult(response, 0, 0, {}, false, {}, 0);
            return response;
        }

        // Allocate host-side storage for every marshalled argument.  Guest
        // addresses are never passed to steamclient.so.  A dummy byte keeps
        // zero-length buffers non-null without changing their reported size.
        std::array<std::vector<uint8_t>, DarlingSteam::Wire::MaxIntegerArguments> storage;
        for (size_t i = 0; i < storage.size(); ++i)
        {
            if (kinds[i] == DarlingSteam::Wire::ArgumentInput ||
                kinds[i] == DarlingSteam::Wire::ArgumentInputOutput)
            {
                storage[i] = buffers[i].data;
                if (storage[i].empty())
                    storage[i].resize(1);
            }
            else if (kinds[i] == DarlingSteam::Wire::ArgumentOutput)
            {
                storage[i].resize(buffers[i].size == 0 ? 1 : buffers[i].size);
            }
            if (kinds[i] != DarlingSteam::Wire::ArgumentScalar)
                integers[i] = reinterpret_cast<uintptr_t>(storage[i].data());
        }

        std::array<double, DarlingSteam::Wire::MaxFloatArguments> floats{};
        for (size_t i = 0; i < floats.size(); ++i)
            floats[i] = bitsDouble(floatBits[i]);

        GenericResult result = function(iface, integers[0], integers[1], integers[2], integers[3],
                                        integers[4], integers[5], integers[6],
                                        floats[0], floats[1], floats[2], floats[3],
                                        floats[4], floats[5], floats[6], floats[7]);

        std::array<DarlingSteam::Wire::Bytes, DarlingSteam::Wire::MaxIntegerArguments> outputs{};
        for (size_t i = 0; i < storage.size(); ++i)
        {
            if (kinds[i] == DarlingSteam::Wire::ArgumentOutput ||
                kinds[i] == DarlingSteam::Wire::ArgumentInputOutput)
            {
                size_t size = buffers[i].size;
                storage[i].resize(size == 0 ? 1 : size);
                outputs[i].assign(storage[i].begin(), storage[i].begin() + size);
            }
        }

        std::string stringResult;
        bool hasString = false;
        if (returnString && result.integer != 0)
        {
            auto *text = reinterpret_cast<const char *>(static_cast<uintptr_t>(result.integer));
            size_t length = 0;
            while (length < DarlingSteam::Wire::MaxStringBytes && text[length] != '\0')
                ++length;
            stringResult.assign(text, length);
            hasString = true;
        }

        uint64_t interfaceHandle = 0;
        if (returnInterface && result.integer != 0)
            interfaceHandle = registerPointer(
                reinterpret_cast<void *>(static_cast<uintptr_t>(result.integer)));

        DarlingSteam::Wire::encodeBufferResult(response, result.integer,
                                               doubleBits(result.floating), outputs, hasString,
                                               stringResult, interfaceHandle);
        return response;
    }

    Encoder nextCallback(Decoder &request, bool &ok)
    {
        Encoder response;
        ok = true;
        uint64_t pipe;
        uint32_t capacity;
        if (!request.getU64(pipe) || !request.getU32(capacity))
        {
            ok = false;
            return response;
        }

        auto empty = [&response]() {
            response.putU32(0);
            response.putU32(0);
            response.putU32(0);
            response.putBlob(nullptr, 0);
        };

        std::lock_guard<std::mutex> lock(mutex);
        if (steam.getCallback == nullptr)
        {
            empty();
            return response;
        }

        CallbackMessage message{};
        std::vector<uint8_t> data(std::min<uint32_t>(capacity, 64 * 1024));
        message.param = data.data();
        message.size = static_cast<int>(data.size());
        int ignored = 0;
        if (!steam.getCallback(static_cast<int>(pipe), &message, &ignored))
        {
            empty();
            return response;
        }

        uint32_t size = message.size > 0 ? static_cast<uint32_t>(message.size) : 0;
        if (size > data.size())
            size = static_cast<uint32_t>(data.size());
        response.putU32(1);
        response.putU32(static_cast<uint32_t>(message.user));
        response.putU32(static_cast<uint32_t>(message.callback));
        response.putBlob(data.data(), size);
        if (steam.freeCallback != nullptr)
            steam.freeCallback(static_cast<int>(pipe));
        return response;
    }

    Encoder callResult(Decoder &request, bool &ok)
    {
        Encoder response;
        ok = true;
        uint64_t pipe, call;
        uint32_t expected, capacity;
        if (!request.getU64(pipe) || !request.getU64(call) ||
            !request.getU32(expected) || !request.getU32(capacity))
        {
            ok = false;
            return response;
        }

        std::lock_guard<std::mutex> lock(mutex);
        std::vector<uint8_t> data(std::min<uint32_t>(capacity, 64 * 1024));
        bool failed = false;
        bool success = steam.getCallResult != nullptr &&
                       steam.getCallResult(static_cast<int>(pipe), call, data.data(),
                                           static_cast<int>(data.size()),
                                           static_cast<int>(expected), &failed);
        uint32_t size = success ? static_cast<uint32_t>(data.size()) : 0;
        response.putU32(success ? 1u : 0u);
        response.putU32(failed ? 1u : 0u);
        response.putBlob(success ? data.data() : nullptr, size);
        return response;
    }

    Encoder checkInterfaces(Decoder &request, bool &ok)
    {
        Encoder response;
        ok = true;
        uint32_t count;
        if (!request.getU32(count) || count > 1024)
        {
            ok = false;
            return response;
        }

        std::vector<std::string> names;
        names.reserve(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            std::string name;
            if (!request.getString(name))
            {
                ok = false;
                return response;
            }
            names.push_back(name);
        }

        std::lock_guard<std::mutex> lock(mutex);
        std::string error;
        if (!steam.ensureLoaded(error))
        {
            ok = false;
            return response;
        }

        response.putU32(count);
        // Older host libraries do not export Steam_IsKnownInterface.  In that
        // case CreateInterface remains the authority: reporting every name as
        // unknown would turn a working library into a false version mismatch.
        for (const auto &name : names)
            response.putU32(steam.isKnownInterface == nullptr ||
                            steam.isKnownInterface(name.c_str()) ? 1u : 0u);
        return response;
    }

    Encoder initGameServer(Decoder &request, bool &ok)
    {
        Encoder response;
        ok = true;
        uint32_t ip = 0;
        uint32_t mode = 0;
        uint16_t gamePort = 0;
        uint16_t queryPort = 0;
        std::string version;
        std::string interfaceVersions;
        if (!request.getU32(ip) || !request.getU16(gamePort) || !request.getU16(queryPort) ||
            !request.getU32(mode) || !request.getString(version) ||
            !request.getString(interfaceVersions))
        {
            ok = false;
            return response;
        }

        std::lock_guard<std::mutex> lock(mutex);
        std::string error;
        if (!steam.ensureLoaded(error) || steam.gameServerInit == nullptr)
        {
            response.putU32(2);
            response.putU64(0);
            response.putU64(0);
            response.putString(error.empty() ? "no game server initializer" : error);
            return response;
        }

        char errorMessage[1024] = {};
        uint32_t result = static_cast<uint32_t>(steam.gameServerInit(
            ip, gamePort, queryPort, mode, version.c_str(), interfaceVersions.c_str(),
            errorMessage));
        uint64_t pipe = steam.gameServerPipe != nullptr ? steam.gameServerPipe() : 0;
        uint64_t user = steam.gameServerUser != nullptr ? steam.gameServerUser() : 0;
        errorMessage[sizeof(errorMessage) - 1] = '\0';
        response.putU32(result);
        response.putU64(pipe);
        response.putU64(user);
        response.putString(result == 0 ? "" : errorMessage);
        return response;
    }

    Encoder shutdownGameServer(Decoder &, bool &ok)
    {
        Encoder response;
        ok = true;
        std::lock_guard<std::mutex> lock(mutex);
        if (steam.gameServerShutdown != nullptr)
            steam.gameServerShutdown();
        return response;
    }

    Encoder gameServerStatus(Decoder &, bool &ok)
    {
        Encoder response;
        ok = true;
        std::lock_guard<std::mutex> lock(mutex);
        bool secure = steam.gameServerSecure != nullptr && steam.gameServerSecure();
        uint64_t steamId = steam.gameServerSteamId != nullptr ? steam.gameServerSteamId() : 0;
        response.putU8(secure ? 1 : 0);
        response.putU64(steamId);
        return response;
    }
};

bool readExact(int fd, void *data, size_t size)
{
    auto *bytes = static_cast<uint8_t *>(data);
    size_t done = 0;
    while (done < size)
    {
        ssize_t n = read(fd, bytes + done, size - done);
        if (n > 0)
        {
            done += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return false;
    }
    return true;
}

bool writeExact(int fd, const void *data, size_t size)
{
    const auto *bytes = static_cast<const uint8_t *>(data);
    size_t done = 0;
    while (done < size)
    {
        ssize_t n = write(fd, bytes + done, size - done);
        if (n > 0)
        {
            done += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return false;
    }
    return true;
}

void serveClient(int fd, Server &server)
{
    struct FdGuard
    {
        int descriptor;
        ~FdGuard() { close(descriptor); }
    } guard{fd};

    while (true)
    {
        uint8_t headerBytes[16];
        DarlingSteam::Wire::Header header;
        if (!readExact(fd, headerBytes, sizeof(headerBytes)) ||
            !DarlingSteam::Wire::decodeHeader(headerBytes, sizeof(headerBytes), header) ||
            header.size > DarlingSteam::Wire::MaxPayload)
            return;

        std::vector<uint8_t> payload(header.size);
        if ((header.size != 0) && !readExact(fd, payload.data(), payload.size()))
            return;

        Decoder decoder(payload.data(), payload.size());
        Encoder response;
        bool ok = true;
        switch (static_cast<Command>(header.command))
        {
        case Command::Ping:
            break;
        case Command::CreateInterface:
            response = server.createInterface(decoder, ok);
            break;
        case Command::Call:
            response = server.call(decoder, ok);
            break;
        case Command::CallBuffers:
            response = server.callBuffers(decoder, ok);
            break;
        case Command::NextCallback:
            response = server.nextCallback(decoder, ok);
            break;
        case Command::GetCallResult:
            response = server.callResult(decoder, ok);
            break;
        case Command::CheckInterfaces:
            response = server.checkInterfaces(decoder, ok);
            break;
        case Command::InitGameServer:
            response = server.initGameServer(decoder, ok);
            break;
        case Command::ShutdownGameServer:
            response = server.shutdownGameServer(decoder, ok);
            break;
        case Command::GameServerStatus:
            response = server.gameServerStatus(decoder, ok);
            break;
        case Command::Shutdown:
            return;
        default:
            ok = false;
            break;
        }
        if (!ok)
            return;

        auto replyHeader = DarlingSteam::Wire::encodeHeader(
            static_cast<Command>(header.command), header.sequence,
            static_cast<uint32_t>(response.bytes().size()));
        if (!writeExact(fd, replyHeader.data(), replyHeader.size()) ||
            (!response.bytes().empty() && !writeExact(fd, response.bytes().data(), response.bytes().size())))
            return;
    }
}

std::string defaultSocketPath()
{
    if (const char *runtimeDir = getenv("XDG_RUNTIME_DIR"); runtimeDir != nullptr && *runtimeDir != '\0')
        return std::string(runtimeDir) + "/darling-steam-bridge.sock";
    return "/tmp/darling-steam-bridge-" + std::to_string(getuid()) + ".sock";
}

// Darling resolves /Volumes/SystemRoot to the real host root.  The guest's
// sockaddr_un has only 104 path bytes, so keep the printed path short.
std::string guestSocketPath(const std::string &hostPath)
{
    constexpr const char *systemRoot = "/Volumes/SystemRoot";
    if (hostPath.rfind(systemRoot, 0) == 0)
        return hostPath;
    return std::string(systemRoot) + hostPath;
}

bool prepareSocketPath(const std::string &path, std::string &error)
{
    struct stat info{};
    if (lstat(path.c_str(), &info) == 0)
    {
        if (!S_ISSOCK(info.st_mode) || info.st_uid != geteuid())
        {
            error = "refusing to replace " + path + ": not a socket owned by this user";
            return false;
        }
        if (unlink(path.c_str()) < 0)
        {
            error = std::string("unlink: ") + strerror(errno);
            return false;
        }
    }
    else if (errno != ENOENT)
    {
        error = std::string("lstat: ") + strerror(errno);
        return false;
    }
    return true;
}

// AF_UNIX bind() creates the socket with 0777 masked by the process umask.
// 0177 makes the initial mode 0600, so the socket is never briefly accessible
// to group or other users before an explicit chmod.  Restore it immediately
// after bind; the helper is still single-threaded here.
class UmaskGuard
{
public:
    explicit UmaskGuard(mode_t mask) : oldMask(umask(mask)) {}
    ~UmaskGuard() { umask(oldMask); }

    UmaskGuard(const UmaskGuard &) = delete;
    UmaskGuard &operator=(const UmaskGuard &) = delete;

private:
    mode_t oldMask;
};

void usage(const char *program)
{
    std::cerr << "usage: " << program << " [--socket PATH] [--steam PATH]\n";
}
} // namespace

int main(int argc, char **argv)
{
    std::string socketPath = defaultSocketPath();
    std::string steamPath;

    for (int i = 1; i < argc; ++i)
    {
        std::string argument(argv[i]);
        if (argument == "--help")
        {
            usage(argv[0]);
            return 0;
        }
        if (argument == "--socket" && i + 1 < argc)
            socketPath = argv[++i];
        else if (argument == "--steam" && i + 1 < argc)
            steamPath = argv[++i];
        else
        {
            usage(argv[0]);
            return 1;
        }
    }

    std::string guestPath = guestSocketPath(socketPath);
    if (socketPath.empty() || socketPath.size() >= sizeof(sockaddr_un::sun_path) ||
        guestPath.size() >= 104)
    {
        std::cerr << "steam-bridge: socket path is too long or empty\n";
        return 1;
    }

    std::string error;
    if (!prepareSocketPath(socketPath, error))
    {
        std::cerr << "steam-bridge: " << error << '\n';
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0)
    {
        perror("socket");
        return 1;
    }

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path, socketPath.c_str(), socketPath.size() + 1);
    socklen_t addressLength = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) +
                                                     socketPath.size() + 1);
    {
        UmaskGuard guard(0177);
        if (bind(listener, reinterpret_cast<sockaddr *>(&address), addressLength) < 0)
        {
            perror("bind");
            close(listener);
            return 1;
        }
    }
    // fchmod pins the mode even on systems that apply a different default to
    // Unix sockets; it does not reopen the path-based creation race.
    if (fchmod(listener, 0600) < 0 || listen(listener, 8) < 0)
    {
        perror("fchmod/listen");
        close(listener);
        unlink(socketPath.c_str());
        return 1;
    }

    Server server;
    if (!steamPath.empty() && !server.steam.load(steamPath, error))
        std::cerr << "steam-bridge: " << error << '\n';

    // The launcher forwards host environment variables into the container;
    // the /Volumes/SystemRoot prefix is the guest spelling of this path.
    std::cout << "STEAM_BRIDGE_SOCKET=" << guestPath << '\n' << std::flush;
    while (true)
    {
        int client = accept(listener, nullptr, nullptr);
        if (client < 0)
        {
            if (errno == EINTR)
                continue;
            perror("accept");
            break;
        }
        std::thread(serveClient, client, std::ref(server)).detach();
    }
    close(listener);
    unlink(socketPath.c_str());
    return 1;
}
