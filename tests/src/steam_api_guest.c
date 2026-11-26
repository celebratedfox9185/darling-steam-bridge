/*
 * Copyright (C) 2026 Darling contributors
 *
 * Guest test for the Steamworks ABI shim.  Checks the documented failure path
 * when no host bridge is configured, plus null/empty-argument edge cases.
 * Link with /usr/lib/libsteam_api.dylib.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                                 \
    do                                                                              \
    {                                                                               \
        if (!(cond))                                                                \
        {                                                                           \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond);                  \
            failures++;                                                             \
        }                                                                           \
    } while (0)

int main(void)
{
    int failures = 0;

    /* Make the "no bridge" case deterministic even if the caller set it. */
    unsetenv("DARLING_STEAM_BRIDGE");
    unsetenv("DARLING_STEAM_BRIDGE_TOKEN");

    void *handle = dlopen("/usr/lib/libsteam_api.dylib", RTLD_LAZY);
    CHECK(handle != NULL);
    if (handle == NULL)
    {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        printf("%s\n", "FAIL");
        return 1;
    }

    int (*init)(void) = (int (*)(void))dlsym(handle, "SteamAPI_Init");
    void (*shutdown)(void) = (void (*)(void))dlsym(handle, "SteamAPI_Shutdown");
    void *(*createInterface)(const char *) = (void *(*)(const char *))dlsym(handle, "SteamInternal_CreateInterface");
    void *(*contextInit)(void *) = (void *(*)(void *))dlsym(handle, "SteamInternal_ContextInit");
    void (*runCallbacks)(void) = (void (*)(void))dlsym(handle, "SteamAPI_RunCallbacks");
    void (*registerCallback)(void *, int) = (void (*)(void *, int))dlsym(handle, "SteamAPI_RegisterCallback");
    uint64_t (*getPipe)(void) = (uint64_t (*)(void))dlsym(handle, "SteamAPI_GetHSteamPipe");
    int (*isRunning)(void) = (int (*)(void))dlsym(handle, "SteamAPI_IsSteamRunning");

    CHECK(init != NULL);
    CHECK(shutdown != NULL);
    CHECK(createInterface != NULL);
    CHECK(contextInit != NULL);
    CHECK(runCallbacks != NULL);
    CHECK(registerCallback != NULL);
    CHECK(getPipe != NULL);
    CHECK(isRunning != NULL);
    if (init == NULL || createInterface == NULL)
    {
        printf("%s\n", "FAIL");
        return 1;
    }

    CHECK(getPipe() == 0);
    CHECK(isRunning() == 0);
    CHECK(createInterface(NULL) == NULL);
    CHECK(createInterface("") == NULL);
    CHECK(createInterface("SteamClient017") == NULL);

    /* SteamAPI_Init must fail cleanly, not crash, without a host bridge. */
    CHECK(init() == 0);
    CHECK(getPipe() == 0);
    registerCallback(NULL, 100);
    runCallbacks();
    shutdown();

    printf("%s\n", failures ? "FAIL" : "PASS");
    return failures != 0;
}
