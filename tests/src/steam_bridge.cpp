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

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace
{
using namespace DarlingSteam::Wire;

int failures = 0;

#define CHECK(condition)                                                            \
    do                                                                              \
    {                                                                               \
        if (!(condition))                                                           \
        {                                                                           \
            std::cerr << "FAIL line " << __LINE__ << ": " #condition << '\n';        \
            ++failures;                                                             \
        }                                                                           \
    } while (false)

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

struct Bridge
{
    pid_t pid = -1;
    int output = -1;
    std::string socketPath;
    std::string guestPath;

    ~Bridge()
    {
        if (pid > 0)
        {
            kill(pid, SIGTERM);
            int status;
            waitpid(pid, &status, 0);
        }
        if (output >= 0)
            close(output);
        if (!socketPath.empty())
            unlink(socketPath.c_str());
        if (!directory.empty())
            rmdir(directory.c_str());
    }

    bool start(const char *bridgePath, const char *mockPath)
    {
        char templatePath[] = "/tmp/steam-bridge-test-XXXXXX";
        char *created = mkdtemp(templatePath);
        if (created == nullptr)
            return false;
        directory = created;
        socketPath = directory + "/bridge.sock";

        int fds[2];
        if (pipe(fds) < 0)
            return false;

        // Force a permissive inherited umask: the helper must still create a
        // 0600 socket.  The child keeps this umask until exec; the test process
        // restores it immediately after fork.
        mode_t previousUmask = umask(0);
        pid = fork();
        if (pid < 0)
        {
            umask(previousUmask);
            close(fds[0]);
            close(fds[1]);
            return false;
        }
        if (pid == 0)
        {
            dup2(fds[1], STDOUT_FILENO);
            close(fds[0]);
            close(fds[1]);
            execl(bridgePath, bridgePath, "--socket", socketPath.c_str(), "--steam", mockPath,
                  static_cast<char *>(nullptr));
            _exit(127);
        }
        umask(previousUmask);
        close(fds[1]);
        output = fds[0];

        std::string buffer;
        const char *socketPrefix = "STEAM_BRIDGE_SOCKET=";
        for (int attempts = 0; attempts < 50 && guestPath.empty(); ++attempts)
        {
            pollfd pollFd{output, POLLIN | POLLHUP, 0};
            int ready = poll(&pollFd, 1, 100);
            if (ready < 0)
            {
                if (errno == EINTR)
                    continue;
                return false;
            }
            if (ready == 0)
                continue;
            uint8_t chunk[4096];
            ssize_t n = read(output, chunk, sizeof(chunk));
            if (n > 0)
                buffer.append(reinterpret_cast<const char *>(chunk), static_cast<size_t>(n));
            if (n == 0)
                return false;

            size_t newline;
            while ((newline = buffer.find('\n')) != std::string::npos)
            {
                std::string line = buffer.substr(0, newline);
                buffer.erase(0, newline + 1);
                if (line.rfind(socketPrefix, 0) == 0)
                    guestPath = line.substr(strlen(socketPrefix));
            }
        }
        return !guestPath.empty();
    }

    int connect() const
    {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0)
            return -1;
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        if (socketPath.size() >= sizeof(address.sun_path))
        {
            close(fd);
            return -1;
        }
        memcpy(address.sun_path, socketPath.c_str(), socketPath.size() + 1);
        socklen_t length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) +
                                                  socketPath.size() + 1);
        if (::connect(fd, reinterpret_cast<sockaddr *>(&address), length) < 0)
        {
            close(fd);
            return -1;
        }
        return fd;
    }

private:
    std::string directory;
};

struct Client
{
    int fd;
    uint32_t sequence = 1;

    bool exchange(Command command, const Bytes &payload, Bytes &response)
    {
        auto header = encodeHeader(command, sequence, static_cast<uint32_t>(payload.size()));
        if (!writeExact(fd, header.data(), header.size()) ||
            (payload.size() != 0 && !writeExact(fd, payload.data(), payload.size())))
            return false;

        uint8_t headerBytes[16];
        Header reply{};
        if (!readExact(fd, headerBytes, sizeof(headerBytes)) ||
            !decodeHeader(headerBytes, sizeof(headerBytes), reply) ||
            reply.command != static_cast<uint16_t>(command) || reply.sequence != sequence)
            return false;
        ++sequence;
        response.resize(reply.size);
        return reply.size == 0 || readExact(fd, response.data(), response.size());
    }
};

bool serverClosed(int fd)
{
    uint8_t byte;
    for (int attempt = 0; attempt < 50; ++attempt)
    {
        ssize_t n = recv(fd, &byte, 1, MSG_DONTWAIT);
        if (n == 0)
            return true;
        if (n > 0)
            return false;
        if (errno == EINTR)
            continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK)
            return false;
        pollfd pollFd{fd, POLLIN | POLLHUP, 0};
        poll(&pollFd, 1, 20);
    }
    return false;
}

void testRpc(const char *bridgePath, const char *mockPath)
{
    Bridge bridge;
    if (!bridge.start(bridgePath, mockPath))
    {
        CHECK(false);
        return;
    }

    int fd = bridge.connect();
    CHECK(fd >= 0);
    if (fd < 0)
        return;
    Client client{fd};

    Bytes response;
    CHECK(client.exchange(Command::Ping, Bytes(), response));
    CHECK(response.empty());

    Encoder names;
    names.putU32(2);
    names.putString("SteamClient017");
    names.putString("BogusInterface999");
    CHECK(client.exchange(Command::CheckInterfaces, names.bytes(), response));
    Decoder known(response.data(), response.size());
    uint32_t count = 0, first = 0, second = 1;
    CHECK(known.getU32(count) && count == 2);
    CHECK(known.getU32(first) && first == 1);
    CHECK(known.getU32(second) && second == 0);
    CHECK(known.valid());

    Encoder create;
    create.putString("SteamClient017");
    CHECK(client.exchange(Command::CreateInterface, create.bytes(), response));
    Decoder created(response.data(), response.size());
    uint64_t handle = 0;
    uint32_t status = 99;
    CHECK(created.getU64(handle) && handle == 1);
    CHECK(created.getU32(status) && status == 0);

    auto call = [&client, &response, handle](uint32_t slot, uint64_t a1, double f1,
                                             uint64_t &integer, double &floating) {
        Encoder encoder;
        IntegerArguments integers{};
        FloatArguments floats{};
        integers[0] = a1;
        memcpy(&floats[0], &f1, sizeof(f1));
        encodeCall(encoder, handle, slot, integers, floats);
        if (!client.exchange(Command::Call, encoder.bytes(), response))
            return false;
        uint64_t floatBits = 0;
        Decoder decoder(response.data(), response.size());
        if (!decodeResult(decoder, integer, floatBits))
            return false;
        memcpy(&floating, &floatBits, sizeof(floating));
        return true;
    };

    uint64_t integer = 0;
    double floating = 0;
    CHECK(call(0, 0, 0, integer, floating) && integer == 42 && floating == 0);
    CHECK(call(2, 42, 0, integer, floating) && integer == 7);
    CHECK(call(6, 10, 2.5, integer, floating) && integer == 11 && floating == 3.5);

    // Typed calls marshal strings and buffers instead of passing guest
    // addresses to the helper.
    IntegerArguments bufferIntegers{};
    FloatArguments bufferFloats{};
    std::array<uint8_t, MaxIntegerArguments> kinds{};
    ArgumentBuffers arguments{};
    kinds[0] = ArgumentInput;
    arguments[0].kind = ArgumentInput;
    arguments[0].data = {'a', 'b', 'c', 0};
    arguments[0].size = static_cast<uint32_t>(arguments[0].data.size());
    kinds[1] = ArgumentOutput;
    arguments[1].kind = ArgumentOutput;
    arguments[1].size = 4;
    kinds[2] = ArgumentInputOutput;
    arguments[2].kind = ArgumentInputOutput;
    arguments[2].data = {0x01, 0x02};
    arguments[2].size = static_cast<uint32_t>(arguments[2].data.size());

    Encoder marshalled;
    encodeCallBuffers(marshalled, handle, 7, bufferIntegers, bufferFloats, kinds, arguments,
                      false, false);
    CHECK(client.exchange(Command::CallBuffers, marshalled.bytes(), response));
    uint64_t integerResult = 0;
    uint64_t floatResult = 0;
    std::array<Bytes, MaxIntegerArguments> outputs{};
    bool hasString = false;
    std::string stringResult;
    uint64_t interfaceHandle = 0;
    Decoder decodedBuffers(response.data(), response.size());
    CHECK(decodeBufferResult(decodedBuffers, integerResult, floatResult, outputs, hasString,
                             stringResult, interfaceHandle));
    CHECK(integerResult == 4); // strlen("abc") + 1
    CHECK(outputs[1] == Bytes({'a', 'b', 'c', 0}));
    CHECK(outputs[2] == Bytes({0xfe, 0x02}));
    CHECK(!hasString && interfaceHandle == 0);

    // String and interface returns are requested separately.
    Encoder stringRequest;
    std::array<uint8_t, MaxIntegerArguments> noKinds{};
    ArgumentBuffers noBuffers{};
    encodeCallBuffers(stringRequest, handle, 8, bufferIntegers, bufferFloats, noKinds, noBuffers,
                      true, false);
    CHECK(client.exchange(Command::CallBuffers, stringRequest.bytes(), response));
    Decoder decodedString(response.data(), response.size());
    CHECK(decodeBufferResult(decodedString, integerResult, floatResult, outputs, hasString,
                             stringResult, interfaceHandle));
    CHECK(hasString && stringResult == "SteamName");

    Encoder interfaceRequest;
    encodeCallBuffers(interfaceRequest, handle, 9, bufferIntegers, bufferFloats, noKinds,
                      noBuffers, false, true);
    CHECK(client.exchange(Command::CallBuffers, interfaceRequest.bytes(), response));
    Decoder decodedInterface(response.data(), response.size());
    CHECK(decodeBufferResult(decodedInterface, integerResult, floatResult, outputs, hasString,
                             stringResult, interfaceHandle));
    CHECK(interfaceHandle == handle); // the mock returns the same interface

    Encoder callbackRequest;
    callbackRequest.putU64(42);
    callbackRequest.putU32(64);
    CHECK(client.exchange(Command::NextCallback, callbackRequest.bytes(), response));
    Decoder callback(response.data(), response.size());
    uint32_t present = 0, user = 0, id = 0;
    Bytes data;
    CHECK(callback.getU32(present) && present == 1);
    CHECK(callback.getU32(user) && user == 7);
    CHECK(callback.getU32(id) && id == 100);
    CHECK(callback.getBlob(data) && data == Bytes({0xaa, 0xbb, 0xcc, 0xdd}));

    CHECK(client.exchange(Command::NextCallback, callbackRequest.bytes(), response));
    Decoder empty(response.data(), response.size());
    CHECK(empty.getU32(present) && present == 0);

    Encoder resultRequest;
    resultRequest.putU64(42);
    resultRequest.putU64(1234);
    resultRequest.putU32(703);
    resultRequest.putU32(64);
    CHECK(client.exchange(Command::GetCallResult, resultRequest.bytes(), response));
    Decoder result(response.data(), response.size());
    uint32_t success = 0, failed = 1;
    CHECK(result.getU32(success) && success == 1);
    CHECK(result.getU32(failed) && failed == 0);
    CHECK(result.getBlob(data) && data.size() == 64 && data[0] == 0x10 && data[7] == 0x17);

    // Game server initialization uses a separate pipe and user, and its
    // callbacks are read from that pipe rather than the client's.
    Encoder failedInit;
    failedInit.putU32(0);
    failedInit.putU16(27015);
    failedInit.putU16(27016);
    failedInit.putU32(3);
    failedInit.putString("bad");
    failedInit.putString("SteamGameServer015");
    CHECK(client.exchange(Command::InitGameServer, failedInit.bytes(), response));
    Decoder failedDecoder(response.data(), response.size());
    uint32_t failedResult = 0;
    uint64_t ignoredPipe = 1;
    uint64_t ignoredUser = 1;
    std::string failedError;
    CHECK(failedDecoder.getU32(failedResult) && failedResult == 3);
    CHECK(failedDecoder.getU64(ignoredPipe) && ignoredPipe == 0);
    CHECK(failedDecoder.getU64(ignoredUser) && ignoredUser == 0);
    CHECK(failedDecoder.getString(failedError) && failedError == "mock init failure");

    Encoder gameServerInit;
    gameServerInit.putU32(0);
    gameServerInit.putU16(27015);
    gameServerInit.putU16(27016);
    gameServerInit.putU32(3); // eServerModeAuthenticationAndSecure
    gameServerInit.putString("1.0.0.0");
    gameServerInit.putString("SteamGameServer015");
    CHECK(client.exchange(Command::InitGameServer, gameServerInit.bytes(), response));
    Decoder gameServer(response.data(), response.size());
    uint32_t initResult = 99;
    uint64_t gamePipe = 0;
    uint64_t gameUser = 0;
    std::string initError;
    CHECK(gameServer.getU32(initResult) && initResult == 0);
    CHECK(gameServer.getU64(gamePipe) && gamePipe == 99);
    CHECK(gameServer.getU64(gameUser) && gameUser == 98);
    CHECK(gameServer.getString(initError) && initError.empty());
    CHECK(gameServer.valid());

    CHECK(client.exchange(Command::GameServerStatus, Bytes(), response));
    Decoder statusDecoder(response.data(), response.size());
    uint8_t secure = 0;
    uint64_t gameId = 0;
    CHECK(statusDecoder.getU8(secure) && secure == 1);
    CHECK(statusDecoder.getU64(gameId) && gameId == 0x1234567890abcdefULL);

    Encoder gameServerCreate;
    gameServerCreate.putString("SteamGameServer015");
    CHECK(client.exchange(Command::CreateInterface, gameServerCreate.bytes(), response));
    Decoder gameCreated(response.data(), response.size());
    uint64_t gameHandle = 0;
    CHECK(gameCreated.getU64(gameHandle) && gameHandle == handle);
    IntegerArguments gameIntegers{};
    FloatArguments gameFloats{};
    gameIntegers[0] = 5;
    Encoder gameCall;
    encodeCall(gameCall, gameHandle, 6, gameIntegers, gameFloats);
    CHECK(client.exchange(Command::Call, gameCall.bytes(), response));
    Decoder gameResult(response.data(), response.size());
    uint64_t gameInteger = 0;
    uint64_t gameFloatBits = 0;
    CHECK(decodeResult(gameResult, gameInteger, gameFloatBits) && gameInteger == 6);

    Encoder gameCallback;
    gameCallback.putU64(gamePipe);
    gameCallback.putU32(64);
    CHECK(client.exchange(Command::NextCallback, gameCallback.bytes(), response));
    Decoder gameCallbackResult(response.data(), response.size());
    CHECK(gameCallbackResult.getU32(present) && present == 1);
    CHECK(gameCallbackResult.getU32(user) && user == 98);
    CHECK(gameCallbackResult.getU32(id) && id == 200);
    CHECK(gameCallbackResult.getBlob(data) &&
          data == Bytes({0xaa, 0xbb, 0xcc, 0xdd, 0x11, 0x22, 0x33, 0x44}));

    CHECK(client.exchange(Command::ShutdownGameServer, Bytes(), response));
    CHECK(response.empty());
    CHECK(client.exchange(Command::GameServerStatus, Bytes(), response));
    Decoder afterShutdown(response.data(), response.size());
    CHECK(afterShutdown.getU8(secure) && secure == 0);
    close(fd);

    // Access control is the socket's file mode; the guest spelling must use
    // /Volumes/SystemRoot so Darling resolves it to the same host path.
    struct stat socketInfo{};
    CHECK(stat(bridge.socketPath.c_str(), &socketInfo) == 0);
    CHECK(S_ISSOCK(socketInfo.st_mode));
    CHECK((socketInfo.st_mode & 0777) == 0600);
    CHECK(bridge.guestPath.rfind("/Volumes/SystemRoot", 0) == 0);

    // A malformed request must not be answered.
    int malformed = bridge.connect();
    CHECK(malformed >= 0);
    if (malformed >= 0)
    {
        Bytes payload(1, 0);
        auto header = encodeHeader(Command::Call, 1, 1);
        CHECK(writeExact(malformed, header.data(), header.size()));
        CHECK(writeExact(malformed, payload.data(), payload.size()));
        CHECK(serverClosed(malformed));
        close(malformed);
    }
}

void testMissingVersionCheck(const char *bridgePath, const char *mockPath)
{
    Bridge bridge;
    if (!bridge.start(bridgePath, mockPath))
    {
        CHECK(false);
        return;
    }

    int fd = bridge.connect();
    CHECK(fd >= 0);
    if (fd < 0)
        return;
    Client client{fd};

    Encoder names;
    names.putU32(1);
    names.putString("SteamClient017");
    Bytes response;
    CHECK(client.exchange(Command::CheckInterfaces, names.bytes(), response));
    Decoder decoder(response.data(), response.size());
    uint32_t count = 0, known = 0;
    CHECK(decoder.getU32(count) && count == 1);
    CHECK(decoder.getU32(known) && known == 1);
    CHECK(decoder.valid());
    close(fd);
}
} // namespace

int main(int argc, char **argv)
{
    if (argc != 4)
    {
        std::cerr << "usage: steam_bridge <bridge> <mock> <mock-without-version-check>\n";
        return 2;
    }
    testRpc(argv[1], argv[2]);
    testMissingVersionCheck(argv[1], argv[3]);
    if (failures != 0)
        return 1;
    std::cout << "steam_bridge: PASS\n";
    return 0;
}
