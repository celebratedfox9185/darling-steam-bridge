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

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/socket.h>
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
    uint64_t token = 0;
    uint16_t port = 0;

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
    }

    bool start(const char *bridgePath, const char *mockPath)
    {
        int fds[2];
        if (pipe(fds) < 0)
            return false;
        pid = fork();
        if (pid < 0)
        {
            close(fds[0]);
            close(fds[1]);
            return false;
        }
        if (pid == 0)
        {
            dup2(fds[1], STDOUT_FILENO);
            close(fds[0]);
            close(fds[1]);
            execl(bridgePath, bridgePath, "--port", "0", "--steam", mockPath,
                  static_cast<char *>(nullptr));
            _exit(127);
        }
        close(fds[1]);
        output = fds[0];

        std::string buffer;
        for (int attempts = 0; attempts < 50 && (token == 0 || port == 0); ++attempts)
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
                const char *tokenPrefix = "STEAM_BRIDGE_TOKEN=";
                const char *portPrefix = "STEAM_BRIDGE_PORT=";
                if (line.rfind(tokenPrefix, 0) == 0)
                    token = strtoull(line.c_str() + strlen(tokenPrefix), nullptr, 0);
                else if (line.rfind(portPrefix, 0) == 0)
                    port = static_cast<uint16_t>(strtoul(line.c_str() + strlen(portPrefix), nullptr, 10));
            }
        }
        return token != 0 && port != 0;
    }

    int connect() const
    {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return -1;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        if (inet_pton(AF_INET, "127.0.0.1", &address.sin_addr) != 1 ||
            ::connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0)
        {
            close(fd);
            return -1;
        }
        return fd;
    }
};

struct Client
{
    int fd;
    uint64_t token;
    uint32_t sequence = 1;

    bool exchange(Command command, const Bytes &payload, Bytes &response,
                  uint64_t overrideToken = 0)
    {
        auto header = encodeHeader(command, sequence, overrideToken != 0 ? overrideToken : token,
                                   static_cast<uint32_t>(payload.size()));
        if (!writeExact(fd, header.data(), header.size()) ||
            (payload.size() != 0 && !writeExact(fd, payload.data(), payload.size())))
            return false;

        uint8_t headerBytes[24];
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
    Client client{fd, bridge.token};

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
    close(fd);

    // A wrong authentication token must be rejected without a reply.
    int bad = bridge.connect();
    CHECK(bad >= 0);
    if (bad >= 0)
    {
        Client badClient{bad, bridge.token};
        auto header = encodeHeader(Command::Ping, badClient.sequence, bridge.token + 1, 0);
        CHECK(writeExact(bad, header.data(), header.size()));
        CHECK(serverClosed(bad));
        close(bad);
    }

    // A malformed request must not be answered either.
    int malformed = bridge.connect();
    CHECK(malformed >= 0);
    if (malformed >= 0)
    {
        Client badClient{malformed, bridge.token};
        Bytes payload(1, 0);
        auto header = encodeHeader(Command::Call, badClient.sequence, bridge.token, 1);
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
    Client client{fd, bridge.token};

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
