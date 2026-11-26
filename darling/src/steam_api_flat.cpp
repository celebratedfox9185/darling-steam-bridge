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
 * The exported names, argument order and vtable ordering below follow the
 * public Steamworks SDK interface contract.  No Valve code is reproduced.
 */

#include "steam_api_internal.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

extern "C" void *SteamInternal_CreateInterface(const char *version);
extern "C" uint64_t SteamGameServer_GetHSteamUser();
extern "C" void *SteamInternal_FindOrCreateGameServerInterface(uint64_t user,
                                                              const char *version);

namespace DarlingSteam
{
namespace
{
uint64_t scalarCall(uint32_t slot, void *self, uint64_t a1 = 0, uint64_t a2 = 0,
                    uint64_t a3 = 0, uint64_t a4 = 0)
{
    return invoke(slot, self, a1, a2, a3, a4, 0, 0, 0,
                  0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0).integer;
}

uint64_t bufferCall(uint32_t slot, void *self, Wire::IntegerArguments integers,
                    Wire::ArgumentBuffers buffers)
{
    Wire::FloatArguments floats{};
    std::array<uint8_t, Wire::MaxIntegerArguments> kinds{};
    for (size_t i = 0; i < kinds.size(); ++i)
        kinds[i] = buffers[i].kind;
    return invokeBuffers(slot, self, integers, floats, kinds, buffers, false, false)
        .value.integer;
}

Wire::ArgumentBuffer inputString(const char *text)
{
    Wire::ArgumentBuffer buffer;
    buffer.kind = Wire::ArgumentInput;
    if (text != nullptr)
        buffer.data.assign(text, text + std::strlen(text) + 1);
    else
        buffer.data.push_back(0);
    buffer.size = static_cast<uint32_t>(buffer.data.size());
    return buffer;
}

Wire::ArgumentBuffer inputBytes(const void *data, uint32_t size)
{
    Wire::ArgumentBuffer buffer;
    buffer.kind = Wire::ArgumentInput;
    if (data != nullptr && size != 0)
        buffer.data.assign(static_cast<const uint8_t *>(data),
                           static_cast<const uint8_t *>(data) + size);
    buffer.size = size;
    return buffer;
}

Wire::ArgumentBuffer outputBuffer(uint32_t size)
{
    Wire::ArgumentBuffer buffer;
    buffer.kind = Wire::ArgumentOutput;
    buffer.size = size;
    // invokeBuffers copies the host's reply into this storage, so it must
    // already be guest-owned and writable.  A dummy byte keeps zero-length
    // buffers non-null without changing their reported size.
    buffer.data.resize(size == 0 ? 1 : size);
    return buffer;
}

const char *cachedString(void *self, uint32_t slot, const BufferCallResult &result)
{
    if (!result.hasString)
        return nullptr;

    uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(self)) * 131u + slot;
    static std::mutex cacheMutex;
    static std::unordered_map<uint64_t, std::unique_ptr<std::string>> cache;
    std::lock_guard<std::mutex> lock(cacheMutex);
    auto &entry = cache[key];
    if (entry == nullptr)
        entry.reset(new std::string);
    *entry = result.stringValue;
    return entry->c_str();
}

BufferCallResult stringCall(uint32_t slot, void *self, Wire::IntegerArguments integers,
                            Wire::ArgumentBuffers buffers)
{
    Wire::FloatArguments floats{};
    std::array<uint8_t, Wire::MaxIntegerArguments> kinds{};
    for (size_t i = 0; i < kinds.size(); ++i)
        kinds[i] = buffers[i].kind;
    return invokeBuffers(slot, self, integers, floats, kinds, buffers, true, false);
}

void *interfaceCall(void *self, uint32_t user, uint32_t pipe, const char *version,
                    uint32_t slot, bool hasUser)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = hasUser ? user : pipe;
    integers[1] = hasUser ? pipe : 0;
    uint32_t stringIndex = hasUser ? 2 : 1;
    integers[stringIndex] = 0;
    buffers[stringIndex] = inputString(version);

    Wire::FloatArguments floats{};
    std::array<uint8_t, Wire::MaxIntegerArguments> kinds{};
    for (size_t i = 0; i < kinds.size(); ++i)
        kinds[i] = buffers[i].kind;
    BufferCallResult result = invokeBuffers(slot, self, integers, floats, kinds, buffers,
                                            false, true);
    if (result.interfaceHandle == 0)
        return nullptr;
    return wrapRemoteHandle(result.interfaceHandle, version);
}
} // namespace
} // namespace DarlingSteam

extern "C"
{
using namespace DarlingSteam;

#define DEFINE_ACCESSOR(name, version)                                                             \
    void *name() { return SteamInternal_CreateInterface(version); }

#define DEFINE_GAMESERVER_ACCESSOR(name, version)                                                  \
    void *name()                                                                                   \
    {                                                                                              \
        return SteamInternal_FindOrCreateGameServerInterface(SteamGameServer_GetHSteamUser(),      \
                                                              version);                            \
    }

DEFINE_ACCESSOR(SteamAPI_SteamUser_v023, "SteamUser023")
DEFINE_ACCESSOR(SteamAPI_SteamFriends_v018, "SteamFriends018")
DEFINE_ACCESSOR(SteamAPI_SteamUtils_v011, "SteamUtils011")
DEFINE_ACCESSOR(SteamAPI_SteamMatchmaking_v009, "SteamMatchmaking009")
DEFINE_ACCESSOR(SteamAPI_SteamMatchmakingServers_v003, "SteamMatchmakingServers003")
DEFINE_ACCESSOR(SteamAPI_SteamParties_v002, "SteamParties002")
DEFINE_ACCESSOR(SteamAPI_SteamRemoteStorage_v016, "SteamRemoteStorage016")
DEFINE_ACCESSOR(SteamAPI_SteamUserStats_v013, "SteamUserStats013")
DEFINE_ACCESSOR(SteamAPI_SteamApps_v009, "SteamApps009")
DEFINE_ACCESSOR(SteamAPI_SteamNetworking_v006, "SteamNetworking006")
DEFINE_ACCESSOR(SteamAPI_SteamScreenshots_v003, "SteamScreenshots003")
DEFINE_ACCESSOR(SteamAPI_SteamMusic_v001, "SteamMusic001")
DEFINE_ACCESSOR(SteamAPI_SteamHTTP_v003, "SteamHTTP003")
DEFINE_ACCESSOR(SteamAPI_SteamInput_v007, "SteamInput007")
DEFINE_ACCESSOR(SteamAPI_SteamController_v008, "SteamController008")
DEFINE_ACCESSOR(SteamAPI_SteamUGC_v021, "SteamUGC021")
DEFINE_ACCESSOR(SteamAPI_SteamHTMLSurface_v005, "SteamHTMLSurface005")
DEFINE_ACCESSOR(SteamAPI_SteamInventory_v003, "SteamInventory003")
DEFINE_ACCESSOR(SteamAPI_SteamTimeline_v004, "SteamTimeline004")
DEFINE_ACCESSOR(SteamAPI_SteamVideo_v007, "SteamVideo007")
DEFINE_ACCESSOR(SteamAPI_SteamParentalSettings_v001, "SteamParentalSettings001")
DEFINE_ACCESSOR(SteamAPI_SteamRemotePlay_v004, "SteamRemotePlay004")
DEFINE_GAMESERVER_ACCESSOR(SteamAPI_SteamGameServer_v015, "SteamGameServer015")
DEFINE_GAMESERVER_ACCESSOR(SteamAPI_SteamGameServerStats_v001, "SteamGameServerStats001")
DEFINE_GAMESERVER_ACCESSOR(SteamAPI_SteamGameServerUtils_v011, "SteamUtils011")
DEFINE_GAMESERVER_ACCESSOR(SteamAPI_SteamGameServerNetworking_v006, "SteamNetworking006")
DEFINE_GAMESERVER_ACCESSOR(SteamAPI_SteamGameServerHTTP_v003, "SteamHTTP003")
DEFINE_GAMESERVER_ACCESSOR(SteamAPI_SteamGameServerUGC_v021, "SteamUGC021")
DEFINE_GAMESERVER_ACCESSOR(SteamAPI_SteamGameServerInventory_v003, "SteamInventory003")
DEFINE_GAMESERVER_ACCESSOR(SteamAPI_SteamGameServerNetworkingMessages_SteamAPI_v002,
                           "SteamNetworkingMessages002")
DEFINE_GAMESERVER_ACCESSOR(SteamAPI_SteamGameServerNetworkingSockets_SteamAPI_v013,
                           "SteamNetworkingSockets013")

#undef DEFINE_ACCESSOR
#undef DEFINE_GAMESERVER_ACCESSOR

// ISteamClient.  Slot numbers include STEAM_PRIVATE_API members: the macro
// changes their C++ access, not their position in the vtable.
uint32_t SteamAPI_ISteamClient_CreateSteamPipe(void *self)
{
    return static_cast<uint32_t>(scalarCall(0, self));
}

bool SteamAPI_ISteamClient_BReleaseSteamPipe(void *self, uint32_t pipe)
{
    return scalarCall(1, self, pipe) != 0;
}

uint32_t SteamAPI_ISteamClient_ConnectToGlobalUser(void *self, uint32_t pipe)
{
    return static_cast<uint32_t>(scalarCall(2, self, pipe));
}

uint32_t SteamAPI_ISteamClient_CreateLocalUser(void *self, uint32_t *pipe, int accountType)
{
    if (pipe == nullptr)
        return 0;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    integers[1] = static_cast<uint64_t>(static_cast<uint32_t>(accountType));
    buffers[0] = outputBuffer(sizeof(uint32_t));
    uint64_t result = bufferCall(3, self, integers, buffers);
    uint32_t value = 0;
    memcpy(&value, buffers[0].data.data(), sizeof(value));
    *pipe = value;
    return static_cast<uint32_t>(result);
}

void SteamAPI_ISteamClient_ReleaseUser(void *self, uint32_t pipe, uint32_t user)
{
    scalarCall(4, self, pipe, user);
}

void *SteamAPI_ISteamClient_GetISteamUser(void *self, uint32_t user, uint32_t pipe,
                                          const char *version)
{
    return interfaceCall(self, user, pipe, version, 5, true);
}

void *SteamAPI_ISteamClient_GetISteamGameServer(void *self, uint32_t user, uint32_t pipe,
                                                const char *version)
{
    return interfaceCall(self, user, pipe, version, 6, true);
}

void *SteamAPI_ISteamClient_GetISteamFriends(void *self, uint32_t user, uint32_t pipe,
                                             const char *version)
{
    return interfaceCall(self, user, pipe, version, 8, true);
}

void *SteamAPI_ISteamClient_GetISteamUtils(void *self, uint32_t pipe, const char *version)
{
    return interfaceCall(self, 0, pipe, version, 9, false);
}

void *SteamAPI_ISteamClient_GetISteamMatchmaking(void *self, uint32_t user, uint32_t pipe,
                                                 const char *version)
{
    return interfaceCall(self, user, pipe, version, 10, true);
}

void *SteamAPI_ISteamClient_GetISteamMatchmakingServers(void *self, uint32_t user, uint32_t pipe,
                                                        const char *version)
{
    return interfaceCall(self, user, pipe, version, 11, true);
}

void *SteamAPI_ISteamClient_GetISteamGenericInterface(void *self, uint32_t user, uint32_t pipe,
                                                      const char *version)
{
    return interfaceCall(self, user, pipe, version, 12, true);
}

void *SteamAPI_ISteamClient_GetISteamUserStats(void *self, uint32_t user, uint32_t pipe,
                                               const char *version)
{
    return interfaceCall(self, user, pipe, version, 13, true);
}

void *SteamAPI_ISteamClient_GetISteamGameServerStats(void *self, uint32_t user, uint32_t pipe,
                                                     const char *version)
{
    return interfaceCall(self, user, pipe, version, 14, true);
}

void *SteamAPI_ISteamClient_GetISteamApps(void *self, uint32_t user, uint32_t pipe,
                                          const char *version)
{
    return interfaceCall(self, user, pipe, version, 15, true);
}

void *SteamAPI_ISteamClient_GetISteamNetworking(void *self, uint32_t user, uint32_t pipe,
                                                const char *version)
{
    return interfaceCall(self, user, pipe, version, 16, true);
}

void *SteamAPI_ISteamClient_GetISteamRemoteStorage(void *self, uint32_t user, uint32_t pipe,
                                                   const char *version)
{
    return interfaceCall(self, user, pipe, version, 17, true);
}

void *SteamAPI_ISteamClient_GetISteamScreenshots(void *self, uint32_t user, uint32_t pipe,
                                                 const char *version)
{
    return interfaceCall(self, user, pipe, version, 18, true);
}

// Slot 19 is the protected RunFrame() declared through STEAM_PRIVATE_API.
uint32_t SteamAPI_ISteamClient_GetIPCCallCount(void *self)
{
    return static_cast<uint32_t>(scalarCall(20, self));
}

bool SteamAPI_ISteamClient_BShutdownIfAllPipesClosed(void *self)
{
    return scalarCall(22, self) != 0;
}

void *SteamAPI_ISteamClient_GetISteamHTTP(void *self, uint32_t user, uint32_t pipe,
                                          const char *version)
{
    return interfaceCall(self, user, pipe, version, 23, true);
}

void *SteamAPI_ISteamClient_GetISteamController(void *self, uint32_t user, uint32_t pipe,
                                                const char *version)
{
    return interfaceCall(self, user, pipe, version, 24, true);
}

void *SteamAPI_ISteamClient_GetISteamUGC(void *self, uint32_t user, uint32_t pipe,
                                         const char *version)
{
    return interfaceCall(self, user, pipe, version, 25, true);
}

void *SteamAPI_ISteamClient_GetISteamMusic(void *self, uint32_t user, uint32_t pipe,
                                           const char *version)
{
    return interfaceCall(self, user, pipe, version, 26, true);
}

void *SteamAPI_ISteamClient_GetISteamHTMLSurface(void *self, uint32_t user, uint32_t pipe,
                                                 const char *version)
{
    return interfaceCall(self, user, pipe, version, 27, true);
}

// Slots 28-30 are deprecated/protected hooks declared through
// STEAM_PRIVATE_API.
void *SteamAPI_ISteamClient_GetISteamInventory(void *self, uint32_t user, uint32_t pipe,
                                               const char *version)
{
    return interfaceCall(self, user, pipe, version, 31, true);
}

void *SteamAPI_ISteamClient_GetISteamVideo(void *self, uint32_t user, uint32_t pipe,
                                           const char *version)
{
    return interfaceCall(self, user, pipe, version, 32, true);
}

void *SteamAPI_ISteamClient_GetISteamParentalSettings(void *self, uint32_t user, uint32_t pipe,
                                                      const char *version)
{
    return interfaceCall(self, user, pipe, version, 33, true);
}

void *SteamAPI_ISteamClient_GetISteamInput(void *self, uint32_t user, uint32_t pipe,
                                           const char *version)
{
    return interfaceCall(self, user, pipe, version, 34, true);
}

void *SteamAPI_ISteamClient_GetISteamParties(void *self, uint32_t user, uint32_t pipe,
                                             const char *version)
{
    return interfaceCall(self, user, pipe, version, 35, true);
}

void *SteamAPI_ISteamClient_GetISteamRemotePlay(void *self, uint32_t user, uint32_t pipe,
                                                const char *version)
{
    return interfaceCall(self, user, pipe, version, 36, true);
}

// ISteamUser.
uint32_t SteamAPI_ISteamUser_GetHSteamUser(void *self)
{
    return static_cast<uint32_t>(scalarCall(0, self));
}

bool SteamAPI_ISteamUser_BLoggedOn(void *self)
{
    return scalarCall(1, self) != 0;
}

uint64_t SteamAPI_ISteamUser_GetSteamID(void *self)
{
    return scalarCall(2, self);
}

bool SteamAPI_ISteamUser_GetUserDataFolder(void *self, char *buffer, int size)
{
    if (buffer == nullptr || size <= 0)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    integers[1] = static_cast<uint32_t>(size);
    buffers[0] = outputBuffer(static_cast<uint32_t>(size));
    bool result = bufferCall(6, self, integers, buffers) != 0;
    memcpy(buffer, buffers[0].data.data(), static_cast<size_t>(size));
    return result;
}

uint32_t SteamAPI_ISteamUser_GetAuthSessionTicket(void *self, void *ticket, int maxTicket,
                                                   uint32_t *ticketSize,
                                                   const void *identity)
{
    (void)identity; // The optional networking identity is not marshalled.
    if (ticket == nullptr || maxTicket <= 0 || ticketSize == nullptr)
        return 0;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[1] = static_cast<uint32_t>(maxTicket);
    buffers[0] = outputBuffer(static_cast<uint32_t>(maxTicket));
    buffers[2] = outputBuffer(sizeof(uint32_t));
    uint64_t result = bufferCall(13, self, integers, buffers);
    memcpy(ticket, buffers[0].data.data(), static_cast<size_t>(maxTicket));
    memcpy(ticketSize, buffers[2].data.data(), sizeof(uint32_t));
    return static_cast<uint32_t>(result);
}

uint32_t SteamAPI_ISteamUser_GetAuthTicketForWebApi(void *self, const char *identity)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(identity);
    return static_cast<uint32_t>(bufferCall(14, self, integers, buffers));
}

int SteamAPI_ISteamUser_BeginAuthSession(void *self, const void *ticket, int ticketSize,
                                         uint64_t steamId)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    integers[1] = static_cast<uint32_t>(ticketSize);
    integers[2] = steamId;
    buffers[0] = inputBytes(ticket, static_cast<uint32_t>(ticketSize > 0 ? ticketSize : 0));
    return static_cast<int>(bufferCall(15, self, integers, buffers));
}

void SteamAPI_ISteamUser_EndAuthSession(void *self, uint64_t steamId)
{
    scalarCall(16, self, steamId);
}

void SteamAPI_ISteamUser_CancelAuthTicket(void *self, uint32_t ticket)
{
    scalarCall(17, self, ticket);
}

int SteamAPI_ISteamUser_UserHasLicenseForApp(void *self, uint64_t steamId, uint32_t appId)
{
    return static_cast<int>(scalarCall(18, self, steamId, appId));
}

bool SteamAPI_ISteamUser_BIsBehindNAT(void *self)
{
    return scalarCall(19, self) != 0;
}

uint64_t SteamAPI_ISteamUser_RequestEncryptedAppTicket(void *self, void *data, int size)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    integers[1] = static_cast<uint32_t>(size);
    buffers[0] = inputBytes(data, static_cast<uint32_t>(size > 0 ? size : 0));
    return bufferCall(21, self, integers, buffers);
}

bool SteamAPI_ISteamUser_GetEncryptedAppTicket(void *self, void *ticket, int maxTicket,
                                                uint32_t *ticketSize)
{
    if (ticket == nullptr || maxTicket <= 0 || ticketSize == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[1] = static_cast<uint32_t>(maxTicket);
    buffers[0] = outputBuffer(static_cast<uint32_t>(maxTicket));
    buffers[2] = outputBuffer(sizeof(uint32_t));
    bool result = bufferCall(22, self, integers, buffers) != 0;
    memcpy(ticket, buffers[0].data.data(), static_cast<size_t>(maxTicket));
    memcpy(ticketSize, buffers[2].data.data(), sizeof(uint32_t));
    return result;
}

int SteamAPI_ISteamUser_GetGameBadgeLevel(void *self, int series, bool foil)
{
    return static_cast<int>(scalarCall(23, self, static_cast<uint32_t>(series), foil ? 1 : 0));
}

int SteamAPI_ISteamUser_GetPlayerSteamLevel(void *self)
{
    return static_cast<int>(scalarCall(24, self));
}

uint64_t SteamAPI_ISteamUser_RequestStoreAuthURL(void *self, const char *url)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(url);
    return bufferCall(25, self, integers, buffers);
}

// ISteamFriends.
const char *SteamAPI_ISteamFriends_GetPersonaName(void *self)
{
    return cachedString(self, 0, stringCall(0, self, {}, {}));
}

int SteamAPI_ISteamFriends_GetPersonaState(void *self)
{
    return static_cast<int>(scalarCall(1, self));
}

int SteamAPI_ISteamFriends_GetFriendCount(void *self, int flags)
{
    return static_cast<int>(scalarCall(2, self, static_cast<uint32_t>(flags)));
}

uint64_t SteamAPI_ISteamFriends_GetFriendByIndex(void *self, int index, int flags)
{
    return scalarCall(3, self, static_cast<uint32_t>(index), static_cast<uint32_t>(flags));
}

int SteamAPI_ISteamFriends_GetFriendRelationship(void *self, uint64_t steamId)
{
    return static_cast<int>(scalarCall(4, self, steamId));
}

int SteamAPI_ISteamFriends_GetFriendPersonaState(void *self, uint64_t steamId)
{
    return static_cast<int>(scalarCall(5, self, steamId));
}

const char *SteamAPI_ISteamFriends_GetFriendPersonaName(void *self, uint64_t steamId)
{
    Wire::IntegerArguments integers{};
    integers[0] = steamId;
    return cachedString(self, 6, stringCall(6, self, integers, {}));
}

int SteamAPI_ISteamFriends_GetFriendSteamLevel(void *self, uint64_t steamId)
{
    return static_cast<int>(scalarCall(9, self, steamId));
}

const char *SteamAPI_ISteamFriends_GetPlayerNickname(void *self, uint64_t steamId)
{
    Wire::IntegerArguments integers{};
    integers[0] = steamId;
    return cachedString(self, 10, stringCall(10, self, integers, {}));
}

int SteamAPI_ISteamFriends_GetFriendsGroupCount(void *self)
{
    return static_cast<int>(scalarCall(11, self));
}

bool SteamAPI_ISteamFriends_HasFriend(void *self, uint64_t steamId, int flags)
{
    return scalarCall(16, self, steamId, static_cast<uint32_t>(flags)) != 0;
}

int SteamAPI_ISteamFriends_GetClanCount(void *self)
{
    return static_cast<int>(scalarCall(17, self));
}

const char *SteamAPI_ISteamFriends_GetClanName(void *self, uint64_t steamId)
{
    Wire::IntegerArguments integers{};
    integers[0] = steamId;
    return cachedString(self, 19, stringCall(19, self, integers, {}));
}

const char *SteamAPI_ISteamFriends_GetClanTag(void *self, uint64_t steamId)
{
    Wire::IntegerArguments integers{};
    integers[0] = steamId;
    return cachedString(self, 20, stringCall(20, self, integers, {}));
}

void SteamAPI_ISteamFriends_SetInGameVoiceSpeaking(void *self, uint64_t steamId, bool speaking)
{
    scalarCall(26, self, steamId, speaking ? 1 : 0);
}

void SteamAPI_ISteamFriends_ActivateGameOverlay(void *self, const char *dialog)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(dialog);
    bufferCall(27, self, integers, buffers);
}

int SteamAPI_ISteamFriends_GetSmallFriendAvatar(void *self, uint64_t steamId)
{
    return static_cast<int>(scalarCall(33, self, steamId));
}

int SteamAPI_ISteamFriends_GetMediumFriendAvatar(void *self, uint64_t steamId)
{
    return static_cast<int>(scalarCall(34, self, steamId));
}

int SteamAPI_ISteamFriends_GetLargeFriendAvatar(void *self, uint64_t steamId)
{
    return static_cast<int>(scalarCall(35, self, steamId));
}

// ISteamUtils.
uint32_t SteamAPI_ISteamUtils_GetSecondsSinceAppActive(void *self)
{
    return static_cast<uint32_t>(scalarCall(0, self));
}

uint32_t SteamAPI_ISteamUtils_GetSecondsSinceComputerActive(void *self)
{
    return static_cast<uint32_t>(scalarCall(1, self));
}

int SteamAPI_ISteamUtils_GetConnectedUniverse(void *self)
{
    return static_cast<int>(scalarCall(2, self));
}

uint32_t SteamAPI_ISteamUtils_GetServerRealTime(void *self)
{
    return static_cast<uint32_t>(scalarCall(3, self));
}

const char *SteamAPI_ISteamUtils_GetIPCountry(void *self)
{
    return cachedString(self, 4, stringCall(4, self, {}, {}));
}

bool SteamAPI_ISteamUtils_GetImageSize(void *self, int image, uint32_t *width, uint32_t *height)
{
    if (width == nullptr || height == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = static_cast<uint32_t>(image);
    buffers[1] = outputBuffer(sizeof(uint32_t));
    buffers[2] = outputBuffer(sizeof(uint32_t));
    bool result = bufferCall(5, self, integers, buffers) != 0;
    memcpy(width, buffers[1].data.data(), sizeof(uint32_t));
    memcpy(height, buffers[2].data.data(), sizeof(uint32_t));
    return result;
}

uint32_t SteamAPI_ISteamUtils_GetCurrentBatteryPower(void *self)
{
    return static_cast<uint32_t>(scalarCall(7, self));
}

uint32_t SteamAPI_ISteamUtils_GetAppID(void *self)
{
    return static_cast<uint32_t>(scalarCall(8, self));
}

void SteamAPI_ISteamUtils_SetOverlayNotificationPosition(void *self, int position)
{
    scalarCall(9, self, static_cast<uint32_t>(position));
}

bool SteamAPI_ISteamUtils_IsAPICallCompleted(void *self, uint64_t call, bool *failed)
{
    if (failed == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = call;
    buffers[1] = outputBuffer(1);
    bool result = bufferCall(10, self, integers, buffers) != 0;
    *failed = buffers[1].data[0] != 0;
    return result;
}

int SteamAPI_ISteamUtils_GetAPICallFailureReason(void *self, uint64_t call)
{
    return static_cast<int>(scalarCall(11, self, call));
}

bool SteamAPI_ISteamUtils_GetAPICallResult(void *self, uint64_t call, void *callback,
                                            int callbackSize, int expected, bool *failed)
{
    if (callback == nullptr || callbackSize <= 0 || failed == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = call;
    integers[2] = static_cast<uint32_t>(callbackSize);
    integers[3] = static_cast<uint32_t>(expected);
    buffers[1] = outputBuffer(static_cast<uint32_t>(callbackSize));
    buffers[4] = outputBuffer(1);
    bool result = bufferCall(12, self, integers, buffers) != 0;
    memcpy(callback, buffers[1].data.data(), static_cast<size_t>(callbackSize));
    *failed = buffers[4].data[0] != 0;
    return result;
}

// Slot 13 is the protected RunFrame() declared through STEAM_PRIVATE_API.
uint32_t SteamAPI_ISteamUtils_GetIPCCallCount(void *self)
{
    return static_cast<uint32_t>(scalarCall(14, self));
}

bool SteamAPI_ISteamUtils_IsOverlayEnabled(void *self)
{
    return scalarCall(16, self) != 0;
}

bool SteamAPI_ISteamUtils_BOverlayNeedsPresent(void *self)
{
    return scalarCall(17, self) != 0;
}

uint64_t SteamAPI_ISteamUtils_CheckFileSignature(void *self, const char *fileName)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(fileName);
    return bufferCall(18, self, integers, buffers);
}

uint32_t SteamAPI_ISteamUtils_GetEnteredGamepadTextLength(void *self)
{
    return static_cast<uint32_t>(scalarCall(20, self));
}

bool SteamAPI_ISteamUtils_GetEnteredGamepadTextInput(void *self, char *text, uint32_t textSize)
{
    if (text == nullptr || textSize == 0)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[1] = textSize;
    buffers[0] = outputBuffer(textSize);
    bool result = bufferCall(21, self, integers, buffers) != 0;
    memcpy(text, buffers[0].data.data(), textSize);
    return result;
}

const char *SteamAPI_ISteamUtils_GetSteamUILanguage(void *self)
{
    return cachedString(self, 22, stringCall(22, self, {}, {}));
}

bool SteamAPI_ISteamUtils_IsSteamRunningInVR(void *self)
{
    return scalarCall(23, self) != 0;
}

void SteamAPI_ISteamUtils_SetOverlayNotificationInset(void *self, int horizontal, int vertical)
{
    scalarCall(24, self, static_cast<uint32_t>(horizontal), static_cast<uint32_t>(vertical));
}

bool SteamAPI_ISteamUtils_IsSteamInBigPictureMode(void *self)
{
    return scalarCall(25, self) != 0;
}

// ISteamApps.
bool SteamAPI_ISteamApps_BIsSubscribed(void *self)
{
    return scalarCall(0, self) != 0;
}

const char *SteamAPI_ISteamApps_GetCurrentGameLanguage(void *self)
{
    return cachedString(self, 4, stringCall(4, self, {}, {}));
}

const char *SteamAPI_ISteamApps_GetAvailableGameLanguages(void *self)
{
    return cachedString(self, 5, stringCall(5, self, {}, {}));
}

bool SteamAPI_ISteamApps_BIsSubscribedApp(void *self, uint32_t appId)
{
    return scalarCall(6, self, appId) != 0;
}

bool SteamAPI_ISteamApps_BIsDlcInstalled(void *self, uint32_t appId)
{
    return scalarCall(7, self, appId) != 0;
}

uint32_t SteamAPI_ISteamApps_GetEarliestPurchaseUnixTime(void *self, uint32_t appId)
{
    return static_cast<uint32_t>(scalarCall(8, self, appId));
}

bool SteamAPI_ISteamApps_BIsSubscribedFromFreeWeekend(void *self)
{
    return scalarCall(9, self) != 0;
}

int SteamAPI_ISteamApps_GetDLCCount(void *self)
{
    return static_cast<int>(scalarCall(10, self));
}

uint32_t SteamAPI_ISteamApps_GetAppInstallDir(void *self, uint32_t appId, char *folder,
                                               uint32_t folderSize)
{
    if (folder == nullptr || folderSize == 0)
        return 0;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = appId;
    integers[2] = folderSize;
    buffers[1] = outputBuffer(folderSize);
    uint64_t result = bufferCall(18, self, integers, buffers);
    memcpy(folder, buffers[1].data.data(), folderSize);
    return static_cast<uint32_t>(result);
}

bool SteamAPI_ISteamApps_BIsAppInstalled(void *self, uint32_t appId)
{
    return scalarCall(19, self, appId) != 0;
}

uint64_t SteamAPI_ISteamApps_GetAppOwner(void *self)
{
    return scalarCall(20, self);
}

uint32_t SteamAPI_ISteamApps_GetAppBuildId(void *self)
{
    return static_cast<uint32_t>(scalarCall(23, self));
}

// ISteamUserStats.
bool SteamAPI_ISteamUserStats_GetStatInt32(void *self, const char *name, int32_t *value)
{
    if (value == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(name);
    buffers[1] = outputBuffer(sizeof(int32_t));
    bool result = bufferCall(0, self, integers, buffers) != 0;
    memcpy(value, buffers[1].data.data(), sizeof(int32_t));
    return result;
}

bool SteamAPI_ISteamUserStats_SetStatInt32(void *self, const char *name, int32_t value)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    integers[1] = static_cast<uint32_t>(value);
    buffers[0] = inputString(name);
    return bufferCall(2, self, integers, buffers) != 0;
}

bool SteamAPI_ISteamUserStats_GetAchievement(void *self, const char *name, bool *achieved)
{
    if (achieved == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(name);
    buffers[1] = outputBuffer(1);
    bool result = bufferCall(5, self, integers, buffers) != 0;
    *achieved = buffers[1].data[0] != 0;
    return result;
}

bool SteamAPI_ISteamUserStats_SetAchievement(void *self, const char *name)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(name);
    return bufferCall(6, self, integers, buffers) != 0;
}

bool SteamAPI_ISteamUserStats_ClearAchievement(void *self, const char *name)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(name);
    return bufferCall(7, self, integers, buffers) != 0;
}

bool SteamAPI_ISteamUserStats_StoreStats(void *self)
{
    return scalarCall(9, self) != 0;
}

uint32_t SteamAPI_ISteamUserStats_GetNumAchievements(void *self)
{
    return static_cast<uint32_t>(scalarCall(13, self));
}

const char *SteamAPI_ISteamUserStats_GetAchievementName(void *self, uint32_t index)
{
    Wire::IntegerArguments integers{};
    integers[0] = index;
    return cachedString(self, 14, stringCall(14, self, integers, {}));
}

// ISteamGameServer.  Slot 0 is the private InitGameServer() member and slot 33
// returns SteamIPAddress_t by value, so neither has a flat wrapper here.
void SteamAPI_ISteamGameServer_SetProduct(void *self, const char *product)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(product);
    bufferCall(1, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_SetGameDescription(void *self, const char *description)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(description);
    bufferCall(2, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_SetModDir(void *self, const char *modDir)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(modDir);
    bufferCall(3, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_SetDedicatedServer(void *self, bool dedicated)
{
    scalarCall(4, self, dedicated ? 1 : 0);
}

void SteamAPI_ISteamGameServer_LogOn(void *self, const char *token)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(token);
    bufferCall(5, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_LogOnAnonymous(void *self)
{
    scalarCall(6, self);
}

void SteamAPI_ISteamGameServer_LogOff(void *self)
{
    scalarCall(7, self);
}

bool SteamAPI_ISteamGameServer_BLoggedOn(void *self)
{
    return scalarCall(8, self) != 0;
}

bool SteamAPI_ISteamGameServer_BSecure(void *self)
{
    return scalarCall(9, self) != 0;
}

uint64_t SteamAPI_ISteamGameServer_GetSteamID(void *self)
{
    return scalarCall(10, self);
}

bool SteamAPI_ISteamGameServer_WasRestartRequested(void *self)
{
    return scalarCall(11, self) != 0;
}

void SteamAPI_ISteamGameServer_SetMaxPlayerCount(void *self, int count)
{
    scalarCall(12, self, static_cast<uint32_t>(count));
}

void SteamAPI_ISteamGameServer_SetBotPlayerCount(void *self, int count)
{
    scalarCall(13, self, static_cast<uint32_t>(count));
}

void SteamAPI_ISteamGameServer_SetServerName(void *self, const char *name)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(name);
    bufferCall(14, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_SetMapName(void *self, const char *name)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(name);
    bufferCall(15, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_SetPasswordProtected(void *self, bool protectedServer)
{
    scalarCall(16, self, protectedServer ? 1 : 0);
}

void SteamAPI_ISteamGameServer_SetSpectatorPort(void *self, uint16_t port)
{
    scalarCall(17, self, port);
}

void SteamAPI_ISteamGameServer_SetSpectatorServerName(void *self, const char *name)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(name);
    bufferCall(18, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_ClearAllKeyValues(void *self)
{
    scalarCall(19, self);
}

void SteamAPI_ISteamGameServer_SetKeyValue(void *self, const char *key, const char *value)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    integers[1] = 0;
    buffers[0] = inputString(key);
    buffers[1] = inputString(value);
    bufferCall(20, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_SetGameTags(void *self, const char *tags)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(tags);
    bufferCall(21, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_SetGameData(void *self, const char *data)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(data);
    bufferCall(22, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_SetRegion(void *self, const char *region)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    buffers[0] = inputString(region);
    bufferCall(23, self, integers, buffers);
}

void SteamAPI_ISteamGameServer_SetAdvertiseServerActive(void *self, bool active)
{
    scalarCall(24, self, active ? 1 : 0);
}

uint32_t SteamAPI_ISteamGameServer_GetAuthSessionTicket(void *self, void *ticket, int maxTicket,
                                                        uint32_t *ticketSize, const void *identity)
{
    (void)identity; // The optional networking identity is not marshalled.
    if (ticket == nullptr || maxTicket <= 0 || ticketSize == nullptr)
        return 0;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[1] = static_cast<uint32_t>(maxTicket);
    buffers[0] = outputBuffer(static_cast<uint32_t>(maxTicket));
    buffers[2] = outputBuffer(sizeof(uint32_t));
    uint64_t result = bufferCall(25, self, integers, buffers);
    memcpy(ticket, buffers[0].data.data(), static_cast<size_t>(maxTicket));
    memcpy(ticketSize, buffers[2].data.data(), sizeof(uint32_t));
    return static_cast<uint32_t>(result);
}

int SteamAPI_ISteamGameServer_BeginAuthSession(void *self, const void *ticket, int ticketSize,
                                               uint64_t steamId)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    integers[1] = static_cast<uint32_t>(ticketSize);
    integers[2] = steamId;
    buffers[0] = inputBytes(ticket, static_cast<uint32_t>(ticketSize > 0 ? ticketSize : 0));
    return static_cast<int>(bufferCall(26, self, integers, buffers));
}

void SteamAPI_ISteamGameServer_EndAuthSession(void *self, uint64_t steamId)
{
    scalarCall(27, self, steamId);
}

void SteamAPI_ISteamGameServer_CancelAuthTicket(void *self, uint32_t ticket)
{
    scalarCall(28, self, ticket);
}

int SteamAPI_ISteamGameServer_UserHasLicenseForApp(void *self, uint64_t steamId, uint32_t appId)
{
    return static_cast<int>(scalarCall(29, self, steamId, appId));
}

bool SteamAPI_ISteamGameServer_RequestUserGroupStatus(void *self, uint64_t user, uint64_t group)
{
    return scalarCall(30, self, user, group) != 0;
}

void SteamAPI_ISteamGameServer_GetGameplayStats(void *self)
{
    scalarCall(31, self);
}

uint64_t SteamAPI_ISteamGameServer_GetServerReputation(void *self)
{
    return scalarCall(32, self);
}

bool SteamAPI_ISteamGameServer_HandleIncomingPacket(void *self, const void *data, int size,
                                                    uint32_t ip, uint16_t port)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = 0;
    integers[1] = static_cast<uint32_t>(size);
    integers[2] = ip;
    integers[3] = port;
    buffers[0] = inputBytes(data, static_cast<uint32_t>(size > 0 ? size : 0));
    return bufferCall(34, self, integers, buffers) != 0;
}

int SteamAPI_ISteamGameServer_GetNextOutgoingPacket(void *self, void *out, int maxOut,
                                                    uint32_t *netAddress, uint16_t *port)
{
    if (out == nullptr || maxOut <= 0 || netAddress == nullptr || port == nullptr)
        return 0;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[1] = static_cast<uint32_t>(maxOut);
    buffers[0] = outputBuffer(static_cast<uint32_t>(maxOut));
    buffers[2] = outputBuffer(sizeof(uint32_t));
    buffers[3] = outputBuffer(sizeof(uint16_t));
    int result = static_cast<int>(bufferCall(35, self, integers, buffers));
    memcpy(out, buffers[0].data.data(), static_cast<size_t>(maxOut));
    memcpy(netAddress, buffers[2].data.data(), sizeof(uint32_t));
    memcpy(port, buffers[3].data.data(), sizeof(uint16_t));
    return result;
}

uint64_t SteamAPI_ISteamGameServer_AssociateWithClan(void *self, uint64_t clan)
{
    return scalarCall(36, self, clan);
}

uint64_t SteamAPI_ISteamGameServer_ComputeNewPlayerCompatibility(void *self, uint64_t player)
{
    return scalarCall(37, self, player);
}

bool SteamAPI_ISteamGameServer_SendUserConnectAndAuthenticate_DEPRECATED(
    void *self, uint32_t ip, const void *authBlob, uint32_t authBlobSize, void *steamId)
{
    if (steamId == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = ip;
    integers[2] = authBlobSize;
    buffers[1] = inputBytes(authBlob, authBlobSize);
    buffers[3] = outputBuffer(sizeof(uint64_t));
    bool result = bufferCall(38, self, integers, buffers) != 0;
    memcpy(steamId, buffers[3].data.data(), sizeof(uint64_t));
    return result;
}

uint64_t SteamAPI_ISteamGameServer_CreateUnauthenticatedUserConnection(void *self)
{
    return scalarCall(39, self);
}

void SteamAPI_ISteamGameServer_SendUserDisconnect_DEPRECATED(void *self, uint64_t steamId)
{
    scalarCall(40, self, steamId);
}

bool SteamAPI_ISteamGameServer_BUpdateUserData(void *self, uint64_t steamId, const char *playerName,
                                               uint32_t score)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = steamId;
    integers[2] = score;
    buffers[1] = inputString(playerName);
    return bufferCall(41, self, integers, buffers) != 0;
}

// ISteamGameServerStats.
uint64_t SteamAPI_ISteamGameServerStats_RequestUserStats(void *self, uint64_t steamId)
{
    return scalarCall(0, self, steamId);
}

bool SteamAPI_ISteamGameServerStats_GetUserStatInt32(void *self, uint64_t steamId,
                                                     const char *name, int32_t *data)
{
    if (data == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = steamId;
    integers[2] = 0;
    buffers[1] = inputString(name);
    buffers[2] = outputBuffer(sizeof(int32_t));
    bool result = bufferCall(1, self, integers, buffers) != 0;
    memcpy(data, buffers[2].data.data(), sizeof(int32_t));
    return result;
}

bool SteamAPI_ISteamGameServerStats_GetUserStatFloat(void *self, uint64_t steamId,
                                                     const char *name, float *data)
{
    if (data == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = steamId;
    integers[2] = 0;
    buffers[1] = inputString(name);
    buffers[2] = outputBuffer(sizeof(float));
    bool result = bufferCall(2, self, integers, buffers) != 0;
    memcpy(data, buffers[2].data.data(), sizeof(float));
    return result;
}

bool SteamAPI_ISteamGameServerStats_GetUserAchievement(void *self, uint64_t steamId,
                                                       const char *name, bool *achieved)
{
    if (achieved == nullptr)
        return false;
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = steamId;
    integers[2] = 0;
    buffers[1] = inputString(name);
    buffers[2] = outputBuffer(sizeof(uint8_t));
    bool result = bufferCall(3, self, integers, buffers) != 0;
    uint8_t value = 0;
    memcpy(&value, buffers[2].data.data(), sizeof(value));
    *achieved = value != 0;
    return result;
}

bool SteamAPI_ISteamGameServerStats_SetUserStatInt32(void *self, uint64_t steamId,
                                                     const char *name, int32_t data)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = steamId;
    integers[2] = static_cast<uint32_t>(data);
    buffers[1] = inputString(name);
    return bufferCall(4, self, integers, buffers) != 0;
}

bool SteamAPI_ISteamGameServerStats_SetUserStatFloat(void *self, uint64_t steamId,
                                                     const char *name, float data)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    Wire::FloatArguments floats{};
    std::array<uint8_t, Wire::MaxIntegerArguments> kinds{};
    integers[0] = steamId;
    buffers[1] = inputString(name);
    memcpy(&floats[0], &data, sizeof(data));
    for (size_t i = 0; i < kinds.size(); ++i)
        kinds[i] = buffers[i].kind;
    return invokeBuffers(5, self, integers, floats, kinds, buffers, false, false).value.integer != 0;
}

bool SteamAPI_ISteamGameServerStats_UpdateUserAvgRateStat(void *self, uint64_t steamId,
                                                          const char *name, float count,
                                                          double sessionLength)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    Wire::FloatArguments floats{};
    std::array<uint8_t, Wire::MaxIntegerArguments> kinds{};
    integers[0] = steamId;
    buffers[1] = inputString(name);
    memcpy(&floats[0], &count, sizeof(count));
    memcpy(&floats[1], &sessionLength, sizeof(sessionLength));
    for (size_t i = 0; i < kinds.size(); ++i)
        kinds[i] = buffers[i].kind;
    return invokeBuffers(6, self, integers, floats, kinds, buffers, false, false).value.integer != 0;
}

bool SteamAPI_ISteamGameServerStats_SetUserAchievement(void *self, uint64_t steamId,
                                                       const char *name)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = steamId;
    buffers[1] = inputString(name);
    return bufferCall(7, self, integers, buffers) != 0;
}

bool SteamAPI_ISteamGameServerStats_ClearUserAchievement(void *self, uint64_t steamId,
                                                         const char *name)
{
    Wire::IntegerArguments integers{};
    Wire::ArgumentBuffers buffers{};
    integers[0] = steamId;
    buffers[1] = inputString(name);
    return bufferCall(8, self, integers, buffers) != 0;
}

uint64_t SteamAPI_ISteamGameServerStats_StoreUserStats(void *self, uint64_t steamId)
{
    return scalarCall(9, self, steamId);
}

} // extern "C"
