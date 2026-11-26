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
 *
 * The Steamworks API names, callback identifiers and interface versions used
 * here are part of the public SDK interface contract.  No Valve code is
 * reproduced.
 */

#include "steam_api_internal.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

extern "C" void *SteamInternal_CreateInterface(const char *version);

namespace DarlingSteam
{
namespace
{
// ESteamAPIInitResult and SteamAPICallCompleted_t::k_iCallback from the public
// Steamworks headers.
enum InitResult
{
    InitOK = 0,
    InitFailedGeneric = 1,
    InitNoSteamClient = 2,
    InitVersionMismatch = 3
};

constexpr uint32_t ApiCallCompletedCallback = 703;
constexpr uint32_t CallbackBufferSize = 16 * 1024;
constexpr uint32_t MaxCallbacksPerFrame = 64;
constexpr const char *ClientInterfaceVersion = "SteamClient017";
// Interface versions SteamGameServer_InitEx asks the host to validate, from
// the public gameserver header.  Embedded NULs separate the names and the
// final two NULs terminate the list.
constexpr char GameServerInterfaceVersions[] =
    "SteamUtils011\0SteamNetworkingUtils003\0SteamGameServer015\0"
    "SteamGameServerStats001\0SteamHTTP003\0SteamInventory003\0SteamNetworking006\0"
    "SteamNetworkingMessages002\0SteamNetworkingSockets013\0SteamUGC021\0";

struct Proxy
{
    void *vtable[Wire::VtableSlots];
    uint64_t handle;
    std::string name;
};

// CallbackMsg_t uses VALVE_CALLBACK_PACK_SMALL on Linux, macOS and FreeBSD,
// including in 64-bit builds.  Its fields sit at offsets 0, 4, 8 and
// 8 + sizeof(void *); total size is 12 + sizeof(void *).  Natural alignment
// would add four bytes of padding before `size`.
#pragma pack(push, 4)
struct CallbackMessage
{
    int user;
    int callback;
    uint8_t *param;
    int size;
};
#pragma pack(pop)
static_assert(offsetof(CallbackMessage, size) == 8 + sizeof(void *),
              "unexpected CallbackMsg_t layout");

struct Connection
{
    std::mutex mutex;
    int fd = -1;
    uint32_t sequence = 1;
    bool tried = false;
    bool initialized = false;

    bool connect()
    {
        if (fd >= 0)
            return true;
        if (tried)
            return false;
        tried = true;

        // The helper prints the guest spelling of this path, which normally
        // starts with /Volumes/SystemRoot so Darling resolves it to the real
        // host filesystem socket.  No token is needed: the socket is mode 0600
        // and owned by the user running both the helper and Darling.
        const char *path = getenv("DARLING_STEAM_BRIDGE_SOCKET");
        if (path == nullptr || *path == '\0')
            return false;
        size_t length = strlen(path);
        if (length >= sizeof(sockaddr_un::sun_path))
            return false;

        signal(SIGPIPE, SIG_IGN);
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0)
            return false;

        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        memcpy(address.sun_path, path, length + 1);
        socklen_t addressLength = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + length + 1);
        if (::connect(fd, reinterpret_cast<sockaddr *>(&address), addressLength) < 0)
        {
            close(fd);
            fd = -1;
            return false;
        }
        return true;
    }

    bool readExact(void *data, size_t size)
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

    bool writeExact(const void *data, size_t size)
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

    bool call(Wire::Command command, const Wire::Bytes &payload, Wire::Bytes &response)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!connect())
            return false;
        if (payload.size() > Wire::MaxPayload)
            return false;

        uint32_t seq = sequence++;
        auto header = Wire::encodeHeader(command, seq, static_cast<uint32_t>(payload.size()));
        if (!writeExact(header.data(), header.size()) ||
            (payload.size() != 0 && !writeExact(payload.data(), payload.size())))
        {
            close(fd);
            fd = -1;
            return false;
        }

        uint8_t headerBytes[16];
        Wire::Header reply;
        if (!readExact(headerBytes, sizeof(headerBytes)) ||
            !Wire::decodeHeader(headerBytes, sizeof(headerBytes), reply) ||
            reply.command != static_cast<uint16_t>(command) || reply.sequence != seq ||
            reply.size > Wire::MaxPayload)
        {
            close(fd);
            fd = -1;
            return false;
        }

        response.resize(reply.size);
        if ((reply.size != 0) && !readExact(response.data(), response.size()))
        {
            close(fd);
            fd = -1;
            return false;
        }
        return true;
    }

    void shutdown()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (fd >= 0)
            close(fd);
        fd = -1;
        initialized = false;
    }
};

Connection &connection()
{
    static Connection instance;
    return instance;
}

struct CallbackRegistration
{
    void *object;
    int id;
    bool gameServer;
};

struct CallResultRegistration
{
    void *object;
    uint64_t call;
    bool gameServer;
};

struct State
{
    std::mutex mutex;
    std::unordered_map<std::string, Proxy *> byName;
    std::unordered_map<void *, Proxy *> byPointer;
    std::vector<CallbackRegistration> callbacks;
    std::vector<CallResultRegistration> callResults;
    void *lastCallbackData = nullptr;
    uint64_t pipe = 0;
    uint64_t user = 0;
    uint64_t gameServerPipe = 0;
    uint64_t gameServerUser = 0;
    bool interfacesCreated = false;
};

State &state()
{
    static State instance;
    return instance;
}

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

// CCallbackBase from the public SDK starts with a vtable pointer followed by
// a uint8 flags byte.  STEAM_GAMESERVER_CALLBACK calls SetGameserverFlag(),
// which sets bit 0x02; those callbacks must be dispatched from the game
// server pipe instead of the client pipe.
bool gameServerFlag(void *object)
{
    if (object == nullptr)
        return false;
    uint8_t flags = 0;
    memcpy(&flags, static_cast<uint8_t *>(object) + sizeof(void *), sizeof(flags));
    return (flags & 0x02) != 0;
}

Proxy *findProxy(void *pointer)
{
    if (pointer == nullptr)
        return nullptr;
    auto &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    auto it = s.byPointer.find(pointer);
    return it == s.byPointer.end() ? nullptr : it->second;
}

Proxy *makeProxy(uint64_t handle, const std::string &key)
{
    if (handle == 0)
        return nullptr;

    auto &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    auto it = s.byName.find(key);
    if (it != s.byName.end())
        return it->second;

    auto *proxy = new Proxy;
    proxy->handle = handle;
    proxy->name = key;
    for (size_t i = 0; i < Wire::VtableSlots; ++i)
        proxy->vtable[i] = reinterpret_cast<void *>(trampolines[i]);
    s.byName.emplace(key, proxy);
    s.byPointer.emplace(proxy, proxy);
    return proxy;
}

bool createClientInterfaces()
{
    auto &s = state();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.interfacesCreated)
            return s.pipe != 0;
        s.interfacesCreated = true;
    }

    // Do not hold the state lock here: interface creation and the calls below
    // both take it again when they look up their proxy.
    void *client = SteamInternal_CreateInterface(ClientInterfaceVersion);
    if (client == nullptr)
        return false;

    // ISteamClient vtable slots: CreateSteamPipe(), ConnectToGlobalUser(pipe).
    uint64_t pipe = invoke(0, client, 0, 0, 0, 0, 0, 0, 0,
                           0, 0, 0, 0, 0, 0, 0, 0).integer;
    if (pipe == 0)
        return false;
    uint64_t user = invoke(2, client, pipe, 0, 0, 0, 0, 0, 0,
                           0, 0, 0, 0, 0, 0, 0, 0).integer;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.pipe = pipe;
        s.user = user;
    }
    return user != 0;
}

bool checkInterfaceVersions(const char *versions)
{
    if (versions == nullptr || *versions == '\0')
        return true;

    std::vector<std::string> requested;
    for (const char *cursor = versions; *cursor != '\0';)
    {
        const char *end = cursor;
        while (*end != '\0')
            ++end;
        if (end == cursor)
            break; // the version list ends with an empty string
        requested.emplace_back(cursor, end);
        cursor = end + 1;
    }
    if (requested.empty())
        return true;

    Wire::Encoder encoder;
    encoder.putU32(static_cast<uint32_t>(requested.size()));
    for (const auto &name : requested)
        encoder.putString(name);

    Wire::Bytes response;
    if (!connection().call(Wire::Command::CheckInterfaces, encoder.bytes(), response))
        return false;

    Wire::Decoder decoder(response.data(), response.size());
    uint32_t count = 0;
    if (!decoder.getU32(count) || count != requested.size())
        return false;
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t known = 0;
        if (!decoder.getU32(known) || known == 0)
            return false;
    }
    return decoder.valid();
}

int initialize(const char *versions, void *errorMessage)
{
    if (errorMessage != nullptr)
        *static_cast<char *>(errorMessage) = '\0';

    int result;
    Wire::Bytes pingResponse;
    if (!connection().call(Wire::Command::Ping, Wire::Bytes(), pingResponse))
        result = InitNoSteamClient;
    else if (!checkInterfaceVersions(versions))
        result = InitVersionMismatch;
    else if (!createClientInterfaces())
        result = InitFailedGeneric;
    else
        result = InitOK;

    {
        std::lock_guard<std::mutex> lock(connection().mutex);
        connection().initialized = result == InitOK;
    }
    return result;
}

void dispatchCallback(void *object, void *data)
{
    auto vtable = *reinterpret_cast<void ***>(object);
    auto run = reinterpret_cast<void (*)(void *, void *)>(vtable[0]);
    run(object, data);
}

void dispatchCallResult(void *object, void *data, bool failed, uint64_t call)
{
    auto vtable = *reinterpret_cast<void ***>(object);
    auto run = reinterpret_cast<void (*)(void *, void *, bool, uint64_t)>(vtable[1]);
    run(object, data, failed, call);
}

bool fetchCallback(uint64_t pipe, uint32_t capacity, int &id, int &user, Wire::Bytes &data)
{
    Wire::Encoder encoder;
    encoder.putU64(pipe);
    encoder.putU32(capacity);
    Wire::Bytes response;
    if (!connection().call(Wire::Command::NextCallback, encoder.bytes(), response))
        return false;

    Wire::Decoder decoder(response.data(), response.size());
    uint32_t present, callbackUser, callbackId;
    if (!decoder.getU32(present) || !decoder.getU32(callbackUser) ||
        !decoder.getU32(callbackId) || !decoder.getBlob(data) || !decoder.valid())
        return false;
    id = static_cast<int>(callbackId);
    user = static_cast<int>(callbackUser);
    return present != 0;
}

bool fetchCallResult(uint64_t pipe, uint64_t call, int expected, Wire::Bytes &data, bool &failed)
{
    Wire::Encoder encoder;
    encoder.putU64(pipe);
    encoder.putU64(call);
    encoder.putU32(static_cast<uint32_t>(expected));
    encoder.putU32(CallbackBufferSize);
    Wire::Bytes response;
    if (!connection().call(Wire::Command::GetCallResult, encoder.bytes(), response))
        return false;

    Wire::Decoder decoder(response.data(), response.size());
    uint32_t success, failure;
    if (!decoder.getU32(success) || !decoder.getU32(failure) ||
        !decoder.getBlob(data) || !decoder.valid())
        return false;
    failed = failure != 0;
    return success != 0;
}

void dispatchCallbacks(uint64_t pipe, bool gameServer)
{
    for (uint32_t i = 0; i < MaxCallbacksPerFrame; ++i)
    {
        int id = 0, ignoredUser = 0;
        Wire::Bytes data;
        if (!fetchCallback(pipe, CallbackBufferSize, id, ignoredUser, data))
            return;

        auto &s = state();
        if (id == static_cast<int>(ApiCallCompletedCallback) && data.size() >= 16)
        {
            uint64_t call = 0;
            int expected = 0;
            memcpy(&call, data.data(), sizeof(call));
            memcpy(&expected, data.data() + 8, sizeof(expected));

            Wire::Bytes result;
            bool failed = false;
            if (!fetchCallResult(pipe, call, expected, result, failed))
                continue;
            std::vector<CallResultRegistration> matches;
            {
                std::lock_guard<std::mutex> lock(s.mutex);
                for (const auto &entry : s.callResults)
                    if (entry.call == call && entry.gameServer == gameServer)
                        matches.push_back(entry);
            }
            for (const auto &entry : matches)
                dispatchCallResult(entry.object, result.data(), failed, call);
        }
        else
        {
            std::vector<void *> matches;
            {
                std::lock_guard<std::mutex> lock(s.mutex);
                for (const auto &entry : s.callbacks)
                    if (entry.id == id && entry.gameServer == gameServer)
                        matches.push_back(entry.object);
            }
            for (void *object : matches)
                dispatchCallback(object, data.data());
        }
    }
}

size_t interfaceVersionListLength(const char *list)
{
    if (list == nullptr)
        return 0;
    size_t length = 0;
    // SteamInternal_GameServer_Init_V2 receives a double-NUL-terminated list.
    while (list[length] != '\0' || list[length + 1] != '\0')
        ++length;
    return length + 2;
}

bool initGameServer(uint32_t ip, uint16_t gamePort, uint16_t queryPort, uint32_t mode,
                    const char *version, const char *interfaceVersions, uint32_t &result,
                    std::string &error)
{
    if (version == nullptr)
        version = "";
    if (interfaceVersions == nullptr)
        interfaceVersions = GameServerInterfaceVersions;

    Wire::Encoder encoder;
    encoder.putU32(ip);
    encoder.putU16(gamePort);
    encoder.putU16(queryPort);
    encoder.putU32(mode);
    encoder.putString(version);
    encoder.putString(std::string(interfaceVersions,
                                  interfaceVersionListLength(interfaceVersions)));

    Wire::Bytes response;
    if (!connection().call(Wire::Command::InitGameServer, encoder.bytes(), response))
        return false;

    Wire::Decoder decoder(response.data(), response.size());
    uint64_t pipe = 0;
    uint64_t user = 0;
    if (!decoder.getU32(result) || !decoder.getU64(pipe) || !decoder.getU64(user) ||
        !decoder.getString(error) || !decoder.valid())
        return false;

    std::lock_guard<std::mutex> lock(state().mutex);
    state().gameServerPipe = result == 0 ? pipe : 0;
    state().gameServerUser = result == 0 ? user : 0;
    return result == 0;
}
} // namespace

GenericResult invoke(uint32_t slot, void *self, uint64_t a1, uint64_t a2, uint64_t a3,
                     uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                     double f1, double f2, double f3, double f4, double f5, double f6,
                     double f7, double f8)
{
    Proxy *proxy = findProxy(self);
    if (proxy == nullptr || slot >= Wire::VtableSlots)
        return {0, 0.0};

    Wire::IntegerArguments integers{{a1, a2, a3, a4, a5, a6, a7, 0}};
    Wire::FloatArguments floats{{doubleBits(f1), doubleBits(f2), doubleBits(f3), doubleBits(f4),
                                 doubleBits(f5), doubleBits(f6), doubleBits(f7), doubleBits(f8)}};
    Wire::Encoder encoder;
    Wire::encodeCall(encoder, proxy->handle, slot, integers, floats);

    Wire::Bytes response;
    if (!connection().call(Wire::Command::Call, encoder.bytes(), response))
        return {0, 0.0};

    uint64_t integer, floatBits;
    Wire::Decoder decoder(response.data(), response.size());
    if (!Wire::decodeResult(decoder, integer, floatBits))
        return {0, 0.0};
    return {integer, bitsDouble(floatBits)};
}

BufferCallResult invokeBuffers(uint32_t slot, void *self,
                               const Wire::IntegerArguments &integers,
                               const Wire::FloatArguments &floats,
                               const std::array<uint8_t, Wire::MaxIntegerArguments> &kinds,
                               const Wire::ArgumentBuffers &buffers, bool returnString,
                               bool returnInterface)
{
    BufferCallResult result;
    Proxy *proxy = findProxy(self);
    if (proxy == nullptr || slot >= Wire::VtableSlots)
        return result;

    Wire::Encoder encoder;
    Wire::encodeCallBuffers(encoder, proxy->handle, slot, integers, floats, kinds, buffers,
                            returnString, returnInterface);

    Wire::Bytes response;
    if (!connection().call(Wire::Command::CallBuffers, encoder.bytes(), response))
        return result;

    std::array<Wire::Bytes, Wire::MaxIntegerArguments> outputs{};
    uint64_t integer = 0;
    uint64_t floatBits = 0;
    Wire::Decoder decoder(response.data(), response.size());
    if (!Wire::decodeBufferResult(decoder, integer, floatBits, outputs, result.hasString,
                                  result.stringValue, result.interfaceHandle))
        return result;

    // Callers only expect buffers for the slots they marked as output/in-out.
    for (size_t i = 0; i < outputs.size(); ++i)
    {
        if (kinds[i] != Wire::ArgumentOutput && kinds[i] != Wire::ArgumentInputOutput)
            continue;
        uint8_t *destination = const_cast<uint8_t *>(buffers[i].data.data());
        size_t size = buffers[i].size;
        if (destination == nullptr || size == 0)
            continue;
        size_t copied = outputs[i].size() < size ? outputs[i].size() : size;
        if (copied != 0)
            memcpy(destination, outputs[i].data(), copied);
    }

    result.value = {integer, bitsDouble(floatBits)};
    return result;
}

void *wrapRemoteHandle(uint64_t handle, const char *name)
{
    // Include the handle: different pipes can return different interfaces for
    // the same version string.
    std::string key;
    if (name != nullptr && *name != '\0')
        key = std::string(name) + "@" + std::to_string(handle);
    else
        key = std::string("$handle:") + std::to_string(handle);
    return makeProxy(handle, key);
}
} // namespace DarlingSteam

extern "C"
{
using namespace DarlingSteam;

void *SteamInternal_CreateInterface(const char *version)
{
    if (version == nullptr || *version == '\0')
        return nullptr;

    Wire::Encoder encoder;
    encoder.putString(version);
    Wire::Bytes response;
    if (!connection().call(Wire::Command::CreateInterface, encoder.bytes(), response))
        return nullptr;

    Wire::Decoder decoder(response.data(), response.size());
    uint64_t handle;
    uint32_t status;
    if (!decoder.getU64(handle) || !decoder.getU32(status) || !decoder.valid() ||
        handle == 0)
        return nullptr;

    return wrapRemoteHandle(handle, version);
}

void *CreateInterface(const char *version, int *returnCode)
{
    void *result = SteamInternal_CreateInterface(version);
    if (returnCode != nullptr)
        *returnCode = result != nullptr ? 0 : 1;
    return result;
}

int SteamAPI_Init()
{
    return initialize(nullptr, nullptr) == InitOK;
}

int SteamAPI_InitSafe()
{
    return SteamAPI_Init();
}

int SteamAPI_InitFlat(void *errorMessage)
{
    return initialize(nullptr, errorMessage);
}

int SteamInternal_SteamAPI_Init(const char *versions, void *errorMessage)
{
    return initialize(versions, errorMessage);
}

void SteamAPI_Shutdown()
{
    connection().shutdown();
}

int SteamAPI_IsSteamRunning()
{
    std::lock_guard<std::mutex> lock(connection().mutex);
    return connection().initialized ? 1 : 0;
}

void SteamAPI_RunCallbacks()
{
    uint64_t pipe;
    {
        std::lock_guard<std::mutex> lock(state().mutex);
        pipe = state().pipe;
    }
    dispatchCallbacks(pipe, false);
}

void SteamGameServer_RunCallbacks()
{
    uint64_t pipe;
    {
        std::lock_guard<std::mutex> lock(state().mutex);
        pipe = state().gameServerPipe;
    }
    dispatchCallbacks(pipe, true);
}

void SteamAPI_RegisterCallback(void *object, int id)
{
    if (object == nullptr || id == 0)
        return;
    std::lock_guard<std::mutex> lock(state().mutex);
    state().callbacks.emplace_back(CallbackRegistration{object, id, gameServerFlag(object)});
}

void SteamAPI_UnregisterCallback(void *object)
{
    std::lock_guard<std::mutex> lock(state().mutex);
    auto &entries = state().callbacks;
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [object](const auto &entry) { return entry.object == object; }),
                  entries.end());
}

void SteamAPI_RegisterCallResult(void *object, uint64_t call)
{
    if (object == nullptr || call == 0)
        return;
    std::lock_guard<std::mutex> lock(state().mutex);
    state().callResults.emplace_back(CallResultRegistration{object, call, gameServerFlag(object)});
}

void SteamAPI_UnregisterCallResult(void *object, uint64_t call)
{
    std::lock_guard<std::mutex> lock(state().mutex);
    auto &entries = state().callResults;
    entries.erase(std::remove_if(entries.begin(), entries.end(), [object, call](const auto &entry) {
                      return entry.object == object && entry.call == call;
                  }),
                  entries.end());
}

void SteamAPI_ReleaseCurrentThreadMemory()
{
}

int SteamAPI_RestartAppIfNecessary(uint32_t appId)
{
    (void)appId;
    // A compatibility library never relaunches the process; false is the
    // documented "continue running" result.
    return 0;
}

const char *SteamAPI_GetSteamInstallPath()
{
    return nullptr;
}

void SteamAPI_SetTryCatchCallbacks(int enabled)
{
    (void)enabled;
}

void SteamAPI_ManualDispatch_Init()
{
}

void SteamAPI_ManualDispatch_RunFrame(uint64_t pipe)
{
    dispatchCallbacks(pipe, false);
}

int SteamAPI_ManualDispatch_GetNextCallback(uint64_t pipe, void *message)
{
    if (message == nullptr)
        return 0;

    int id = 0, user = 0;
    Wire::Bytes data;
    if (!fetchCallback(pipe, CallbackBufferSize, id, user, data))
        return 0;

    auto &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    free(s.lastCallbackData);
    s.lastCallbackData = malloc(data.size());
    if (s.lastCallbackData == nullptr)
        return 0;
    memcpy(s.lastCallbackData, data.data(), data.size());

    auto *callback = static_cast<CallbackMessage *>(message);
    callback->user = user;
    callback->callback = id;
    callback->param = static_cast<uint8_t *>(s.lastCallbackData);
    callback->size = static_cast<int>(data.size());
    return 1;
}

void SteamAPI_ManualDispatch_FreeLastCallback(uint64_t pipe)
{
    (void)pipe;
    std::lock_guard<std::mutex> lock(state().mutex);
    free(state().lastCallbackData);
    state().lastCallbackData = nullptr;
}

int SteamAPI_ManualDispatch_GetAPICallResult(uint64_t pipe, uint64_t call, void *callback,
                                             int size, int expected, void *failed)
{
    Wire::Bytes data;
    bool callFailed = false;
    if (callback == nullptr || size < 0 ||
        !fetchCallResult(pipe, call, expected, data, callFailed))
        return 0;
    size_t copied = data.size() < static_cast<size_t>(size) ? data.size() : static_cast<size_t>(size);
    memcpy(callback, data.data(), copied);
    if (failed != nullptr)
        *static_cast<uint8_t *>(failed) = callFailed ? 1 : 0;
    return copied == data.size() ? 1 : 0;
}

uint64_t SteamAPI_GetHSteamPipe()
{
    std::lock_guard<std::mutex> lock(state().mutex);
    return state().pipe;
}

uint64_t SteamAPI_GetHSteamUser()
{
    std::lock_guard<std::mutex> lock(state().mutex);
    return state().user;
}

int SteamGameServer_InitEx(uint32_t ip, uint16_t gamePort, uint16_t queryPort, uint32_t mode,
                           const char *version, char *errorMessage)
{
    uint32_t result = InitNoSteamClient;
    std::string error;
    initGameServer(ip, gamePort, queryPort, mode, version, nullptr, result, error);
    if (errorMessage != nullptr)
    {
        size_t length = error.size() < 1023 ? error.size() : 1023;
        memcpy(errorMessage, error.data(), length);
        errorMessage[length] = '\0';
    }
    return static_cast<int>(result);
}

bool SteamGameServer_Init(uint32_t ip, uint16_t gamePort, uint16_t queryPort, uint32_t mode,
                          const char *version)
{
    return SteamGameServer_InitEx(ip, gamePort, queryPort, mode, version, nullptr) == InitOK;
}

int SteamInternal_GameServer_Init_V2(uint32_t ip, uint16_t gamePort, uint16_t queryPort,
                                     uint32_t mode, const char *version,
                                     const char *interfaceVersions, char *errorMessage)
{
    uint32_t result = InitNoSteamClient;
    std::string error;
    initGameServer(ip, gamePort, queryPort, mode, version, interfaceVersions, result, error);
    if (errorMessage != nullptr)
    {
        size_t length = error.size() < 1023 ? error.size() : 1023;
        memcpy(errorMessage, error.data(), length);
        errorMessage[length] = '\0';
    }
    return static_cast<int>(result);
}

void SteamGameServer_Shutdown()
{
    Wire::Bytes response;
    connection().call(Wire::Command::ShutdownGameServer, Wire::Bytes(), response);
    std::lock_guard<std::mutex> lock(state().mutex);
    state().gameServerPipe = 0;
    state().gameServerUser = 0;
}

static bool gameServerStatus(bool &secure, uint64_t &steamId)
{
    Wire::Bytes response;
    if (!connection().call(Wire::Command::GameServerStatus, Wire::Bytes(), response))
        return false;
    Wire::Decoder decoder(response.data(), response.size());
    uint8_t secureFlag = 0;
    if (!decoder.getU8(secureFlag) || !decoder.getU64(steamId) || !decoder.valid())
        return false;
    secure = secureFlag != 0;
    return true;
}

bool SteamGameServer_BSecure()
{
    bool secure = false;
    uint64_t ignored = 0;
    return gameServerStatus(secure, ignored) && secure;
}

uint64_t SteamGameServer_GetSteamID()
{
    bool ignoredSecure = false;
    uint64_t steamId = 0;
    gameServerStatus(ignoredSecure, steamId);
    return steamId;
}

void SteamGameServer_ReleaseCurrentThreadMemory()
{
}

uint64_t SteamGameServer_GetHSteamPipe()
{
    std::lock_guard<std::mutex> lock(state().mutex);
    return state().gameServerPipe;
}

uint64_t SteamGameServer_GetHSteamUser()
{
    std::lock_guard<std::mutex> lock(state().mutex);
    return state().gameServerUser;
}

void *SteamInternal_FindOrCreateUserInterface(uint64_t user, const char *version)
{
    (void)user;
    return SteamInternal_CreateInterface(version);
}

void *SteamInternal_FindOrCreateGameServerInterface(uint64_t user, const char *version)
{
    (void)user;
    // The host owns the game server pipe established by SteamGameServer_Init.
    // Interface names are still resolved by CreateInterface; the returned
    // pointer is wrapped as a guest proxy just like a client interface.
    return SteamInternal_CreateInterface(version);
}

void *SteamInternal_ContextInit(void *context)
{
    if (context == nullptr)
        return nullptr;

    // Public layout: { void (*init)(void **slot); uintptr_t counter; void *ptr; }.
    // The init callback receives a pointer to the third word, not the whole
    // context.  A mutex substitutes for Valve's reentrancy counter.
    auto *words = static_cast<uintptr_t *>(context);
    static std::mutex contextMutex;
    std::lock_guard<std::mutex> lock(contextMutex);
    if (words[2] == 0 && words[0] != 0)
    {
        auto init = reinterpret_cast<void (*)(void **)>(words[0]);
        init(reinterpret_cast<void **>(&words[2]));
    }
    return reinterpret_cast<void *>(words[2]);
}

void SteamAPI_WriteMiniDump(uint32_t code, void *info, uint32_t build)
{
    (void)code;
    (void)info;
    (void)build;
}

void SteamAPI_SetMiniDumpComment(const char *comment)
{
    (void)comment;
}
} // extern "C"
