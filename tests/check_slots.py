#!/usr/bin/env python3
"""Pin the vtable slots used by the hand-written flat wrappers.

These indices come from the public Steamworks header declaration order.  In
particular, STEAM_PRIVATE_API members still occupy vtable slots; only their
C++ access changes.  This check catches accidental off-by-one errors when the
wrappers are edited.
"""

import re
import sys
from pathlib import Path

SOURCE = Path(__file__).resolve().parent.parent / "darling" / "src" / "steam_api_flat.cpp"

EXPECTED = {
    # ISteamClient
    "SteamAPI_ISteamClient_CreateSteamPipe": 0,
    "SteamAPI_ISteamClient_BReleaseSteamPipe": 1,
    "SteamAPI_ISteamClient_ConnectToGlobalUser": 2,
    "SteamAPI_ISteamClient_CreateLocalUser": 3,
    "SteamAPI_ISteamClient_ReleaseUser": 4,
    "SteamAPI_ISteamClient_GetISteamUser": 5,
    "SteamAPI_ISteamClient_GetISteamFriends": 8,
    "SteamAPI_ISteamClient_GetISteamUtils": 9,
    "SteamAPI_ISteamClient_GetISteamMatchmaking": 10,
    "SteamAPI_ISteamClient_GetISteamMatchmakingServers": 11,
    "SteamAPI_ISteamClient_GetISteamGenericInterface": 12,
    "SteamAPI_ISteamClient_GetISteamUserStats": 13,
    "SteamAPI_ISteamClient_GetISteamApps": 15,
    "SteamAPI_ISteamClient_GetISteamNetworking": 16,
    "SteamAPI_ISteamClient_GetISteamRemoteStorage": 17,
    "SteamAPI_ISteamClient_GetISteamScreenshots": 18,
    "SteamAPI_ISteamClient_GetIPCCallCount": 20,
    "SteamAPI_ISteamClient_BShutdownIfAllPipesClosed": 22,
    "SteamAPI_ISteamClient_GetISteamHTTP": 23,
    "SteamAPI_ISteamClient_GetISteamController": 24,
    "SteamAPI_ISteamClient_GetISteamUGC": 25,
    "SteamAPI_ISteamClient_GetISteamMusic": 26,
    "SteamAPI_ISteamClient_GetISteamHTMLSurface": 27,
    "SteamAPI_ISteamClient_GetISteamInventory": 31,
    "SteamAPI_ISteamClient_GetISteamVideo": 32,
    "SteamAPI_ISteamClient_GetISteamParentalSettings": 33,
    "SteamAPI_ISteamClient_GetISteamInput": 34,
    "SteamAPI_ISteamClient_GetISteamParties": 35,
    "SteamAPI_ISteamClient_GetISteamRemotePlay": 36,
    # ISteamUser
    "SteamAPI_ISteamUser_GetHSteamUser": 0,
    "SteamAPI_ISteamUser_BLoggedOn": 1,
    "SteamAPI_ISteamUser_GetSteamID": 2,
    "SteamAPI_ISteamUser_GetUserDataFolder": 6,
    "SteamAPI_ISteamUser_GetAuthSessionTicket": 13,
    "SteamAPI_ISteamUser_GetAuthTicketForWebApi": 14,
    "SteamAPI_ISteamUser_BeginAuthSession": 15,
    "SteamAPI_ISteamUser_EndAuthSession": 16,
    "SteamAPI_ISteamUser_CancelAuthTicket": 17,
    "SteamAPI_ISteamUser_UserHasLicenseForApp": 18,
    "SteamAPI_ISteamUser_BIsBehindNAT": 19,
    "SteamAPI_ISteamUser_RequestEncryptedAppTicket": 21,
    "SteamAPI_ISteamUser_GetEncryptedAppTicket": 22,
    "SteamAPI_ISteamUser_GetGameBadgeLevel": 23,
    "SteamAPI_ISteamUser_GetPlayerSteamLevel": 24,
    "SteamAPI_ISteamUser_RequestStoreAuthURL": 25,
    # ISteamFriends
    "SteamAPI_ISteamFriends_GetPersonaName": 0,
    "SteamAPI_ISteamFriends_GetPersonaState": 1,
    "SteamAPI_ISteamFriends_GetFriendCount": 2,
    "SteamAPI_ISteamFriends_GetFriendByIndex": 3,
    "SteamAPI_ISteamFriends_GetFriendRelationship": 4,
    "SteamAPI_ISteamFriends_GetFriendPersonaState": 5,
    "SteamAPI_ISteamFriends_GetFriendPersonaName": 6,
    "SteamAPI_ISteamFriends_GetFriendSteamLevel": 9,
    "SteamAPI_ISteamFriends_GetPlayerNickname": 10,
    "SteamAPI_ISteamFriends_GetFriendsGroupCount": 11,
    "SteamAPI_ISteamFriends_HasFriend": 16,
    "SteamAPI_ISteamFriends_GetClanCount": 17,
    "SteamAPI_ISteamFriends_GetClanName": 19,
    "SteamAPI_ISteamFriends_GetClanTag": 20,
    "SteamAPI_ISteamFriends_SetInGameVoiceSpeaking": 26,
    "SteamAPI_ISteamFriends_ActivateGameOverlay": 27,
    "SteamAPI_ISteamFriends_GetSmallFriendAvatar": 33,
    "SteamAPI_ISteamFriends_GetMediumFriendAvatar": 34,
    "SteamAPI_ISteamFriends_GetLargeFriendAvatar": 35,
    # ISteamUtils
    "SteamAPI_ISteamUtils_GetSecondsSinceAppActive": 0,
    "SteamAPI_ISteamUtils_GetSecondsSinceComputerActive": 1,
    "SteamAPI_ISteamUtils_GetConnectedUniverse": 2,
    "SteamAPI_ISteamUtils_GetServerRealTime": 3,
    "SteamAPI_ISteamUtils_GetIPCountry": 4,
    "SteamAPI_ISteamUtils_GetImageSize": 5,
    "SteamAPI_ISteamUtils_GetCurrentBatteryPower": 7,
    "SteamAPI_ISteamUtils_GetAppID": 8,
    "SteamAPI_ISteamUtils_SetOverlayNotificationPosition": 9,
    "SteamAPI_ISteamUtils_IsAPICallCompleted": 10,
    "SteamAPI_ISteamUtils_GetAPICallFailureReason": 11,
    "SteamAPI_ISteamUtils_GetAPICallResult": 12,
    "SteamAPI_ISteamUtils_GetIPCCallCount": 14,
    "SteamAPI_ISteamUtils_IsOverlayEnabled": 16,
    "SteamAPI_ISteamUtils_BOverlayNeedsPresent": 17,
    "SteamAPI_ISteamUtils_CheckFileSignature": 18,
    "SteamAPI_ISteamUtils_GetEnteredGamepadTextLength": 20,
    "SteamAPI_ISteamUtils_GetEnteredGamepadTextInput": 21,
    "SteamAPI_ISteamUtils_GetSteamUILanguage": 22,
    "SteamAPI_ISteamUtils_IsSteamRunningInVR": 23,
    "SteamAPI_ISteamUtils_SetOverlayNotificationInset": 24,
    "SteamAPI_ISteamUtils_IsSteamInBigPictureMode": 25,
    # ISteamApps
    "SteamAPI_ISteamApps_BIsSubscribed": 0,
    "SteamAPI_ISteamApps_GetCurrentGameLanguage": 4,
    "SteamAPI_ISteamApps_GetAvailableGameLanguages": 5,
    "SteamAPI_ISteamApps_BIsSubscribedApp": 6,
    "SteamAPI_ISteamApps_BIsDlcInstalled": 7,
    "SteamAPI_ISteamApps_GetEarliestPurchaseUnixTime": 8,
    "SteamAPI_ISteamApps_BIsSubscribedFromFreeWeekend": 9,
    "SteamAPI_ISteamApps_GetDLCCount": 10,
    "SteamAPI_ISteamApps_GetAppInstallDir": 18,
    "SteamAPI_ISteamApps_BIsAppInstalled": 19,
    "SteamAPI_ISteamApps_GetAppOwner": 20,
    "SteamAPI_ISteamApps_GetAppBuildId": 23,
    # ISteamUserStats
    "SteamAPI_ISteamUserStats_GetStatInt32": 0,
    "SteamAPI_ISteamUserStats_SetStatInt32": 2,
    "SteamAPI_ISteamUserStats_GetAchievement": 5,
    "SteamAPI_ISteamUserStats_SetAchievement": 6,
    "SteamAPI_ISteamUserStats_ClearAchievement": 7,
    "SteamAPI_ISteamUserStats_StoreStats": 9,
    "SteamAPI_ISteamUserStats_GetNumAchievements": 13,
    "SteamAPI_ISteamUserStats_GetAchievementName": 14,
}

FUNCTION = re.compile(
    r"(?ms)^[A-Za-z_][A-Za-z0-9_:<>,\s\*]*\b(SteamAPI_ISteam[A-Za-z0-9_]+)\s*\([^)]*\)\s*\{(.*?)^\}"
)
SCALAR_SLOT = re.compile(r"\b(?:scalarCall|bufferCall|stringCall)\((\d+)")
INTERFACE_SLOT = re.compile(r"\binterfaceCall\([^\n]*?,\s*(\d+),\s*(?:true|false)\)")


def main():
    text = SOURCE.read_text()
    found = {}
    for match in FUNCTION.finditer(text):
        name, body = match.group(1), match.group(2)
        slot = SCALAR_SLOT.search(body) or INTERFACE_SLOT.search(body)
        if slot:
            found[name] = int(slot.group(1))

    ok = True
    for name, expected in EXPECTED.items():
        actual = found.get(name)
        if actual != expected:
            print(f"{name}: expected slot {expected}, found {actual}", file=sys.stderr)
            ok = False
    if not ok:
        return 1
    print(f"steam_slots: PASS ({len(EXPECTED)} wrappers)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
