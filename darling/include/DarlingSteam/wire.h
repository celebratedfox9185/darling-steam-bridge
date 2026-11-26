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

#ifndef DARLING_STEAM_WIRE_H
#define DARLING_STEAM_WIRE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace DarlingSteam
{
namespace Wire
{
using Bytes = std::vector<uint8_t>;

// Wire values are little-endian on every platform Darling supports.
enum : uint32_t
{
    Magic = 0x31574453, // "DSW1"
    Version = 3,
    MaxPayload = 16u * 1024u * 1024u,
    MaxBufferBytes = 64u * 1024u,
    MaxStringBytes = 16u * 1024u,

    // Generic vtable calls forward integer/pointer arguments and floating-point
    // arguments in two separate groups.  The integer array holds the arguments
    // after `this`; the last slot is reserved so the layout can grow.
    MaxIntegerArguments = 8,
    MaxFloatArguments = 8,

    // The shim creates a fixed-size vtable for each remote interface.  Real
    // Steamworks interfaces are far smaller; the extra entries simply report
    // an error if an out-of-date game reaches past the implemented version.
    VtableSlots = 128
};

enum class Command : uint16_t
{
    Invalid = 0,
    Ping = 1,
    CreateInterface = 2,
    Call = 3,
    NextCallback = 4,
    GetCallResult = 5,
    Shutdown = 6,
    CheckInterfaces = 7,
    CallBuffers = 8,
    InitGameServer = 9,
    ShutdownGameServer = 10,
    GameServerStatus = 11
};

// Transport: a stream AF_UNIX socket.  Access is controlled by filesystem
// permissions on the socket (the helper creates it mode 0600), so no secret is
// carried in the header.  Version 3 removed the token field used by version 2.
//
// Payload layouts (all scalars are little-endian):
//   Ping            request: empty                 response: empty
//   CreateInterface request: string version        response: u64 handle, u32 status
//   Call            request: u64 handle, u32 slot,
//                            MaxIntegerArguments * u64,
//                            MaxFloatArguments * u64 bit patterns
//                   response: u64 integer, u64 float bit pattern
//   NextCallback    request: u64 pipe, u32 capacity
//                   response: u32 present, u32 user, u32 callback id, blob payload
//   GetCallResult   request: u64 pipe, u64 call, u32 expected, u32 capacity
//                   response: u32 success, u32 failed, blob payload
//   Shutdown        request: empty                 response: empty
//   CheckInterfaces request: u32 count, count strings
//                   response: count u32 flags (1 = known, 0 = unknown)
//   InitGameServer  request: u32 ip, u16 gamePort, u16 queryPort, u32 mode,
//                            string version, string interfaceVersions
//                   response: u32 result, u64 pipe, u64 user, string error
//   ShutdownGameServer request/response: empty
//   GameServerStatus request: empty
//                   response: u8 secure, u64 steamId
//   CallBuffers     request: u64 handle, u32 slot,
//                            MaxIntegerArguments * u64,
//                            MaxFloatArguments * u64 bit patterns,
//                            MaxIntegerArguments * u8 argument kinds,
//                            one encoded buffer per non-scalar argument,
//                            u8 returnString, u8 returnInterface
//                   response: u64 integer, u64 float bit pattern,
//                             u8 output count, that many blobs in argument order,
//                             u8 string present, blob string,
//                             u64 remote interface handle (0 when not requested)
//
// Blobs and strings carry a u32 byte count.  Both sides must change this
// comment together with Version when a layout changes.  CallBuffers exists so
// typed flat-API wrappers can pass strings and byte buffers without exposing
// guest addresses to the host.  The helper allocates host buffers from the
// lengths in the request, replays the vtable slot, and returns their contents;
// the guest wrapper copies them back into the caller's memory.

struct Header
{
    uint32_t magic;
    uint16_t version;
    uint16_t command;
    uint32_t sequence;
    uint32_t size;
};

class Encoder
{
public:
    void putU8(uint8_t value);
    void putU16(uint16_t value);
    void putU32(uint32_t value);
    void putU64(uint64_t value);
    void putDouble(double value);
    void putString(const std::string &value);
    // Both strings and blobs are encoded as a uint32 byte count followed by
    // the bytes, so Decoder::getString/getBlob are their exact inverses.
    void putBlob(const void *data, size_t size);

    Bytes &bytes() { return m_bytes; }
    const Bytes &bytes() const { return m_bytes; }

private:
    Bytes m_bytes;
};

class Decoder
{
public:
    Decoder(const uint8_t *data, size_t size);

    bool getU8(uint8_t &value);
    bool getU16(uint16_t &value);
    bool getU32(uint32_t &value);
    bool getU64(uint64_t &value);
    bool getDouble(double &value);
    bool getString(std::string &value);
    bool getBlob(Bytes &value);
    bool getBlob(void *data, size_t size);

    bool valid() const { return m_valid && m_offset <= m_size; }
    size_t remaining() const { return m_size - m_offset; }

private:
    bool take(void *data, size_t size);

    const uint8_t *m_data;
    size_t m_size;
    size_t m_offset;
    bool m_valid;
};

Bytes encodeHeader(Command command, uint32_t sequence, uint32_t payloadSize);
bool decodeHeader(const uint8_t *data, size_t size, Header &header);

// Helpers for the common call payload.  They keep the integer and FP argument
// groups in a single place so both sides encode them identically.  The integer
// array holds the arguments *after* `this`; unused slots are zero.
using IntegerArguments = std::array<uint64_t, MaxIntegerArguments>;
using FloatArguments = std::array<uint64_t, MaxFloatArguments>;

// How one integer/pointer argument of a CallBuffers request is marshalled.
enum ArgumentKind : uint8_t
{
    ArgumentScalar = 0,
    ArgumentInput = 1,
    ArgumentOutput = 2,
    ArgumentInputOutput = 3
};

struct ArgumentBuffer
{
    uint8_t kind = ArgumentScalar;
    uint32_t size = 0;
    Bytes data;
};

using ArgumentBuffers = std::array<ArgumentBuffer, MaxIntegerArguments>;

void encodeCall(Encoder &encoder, uint64_t handle, uint32_t slot,
                const IntegerArguments &integers, const FloatArguments &floats);
bool decodeCall(Decoder &decoder, uint64_t &handle, uint32_t &slot,
                IntegerArguments &integers, FloatArguments &floats);

// SysV AMD64 and AAPCS64 return integer-like and floating-point values in
// different registers.  A generic wrapper must carry both words back to the
// guest or methods returning float/double would see random data in their
// floating-point return register.
void encodeResult(Encoder &encoder, uint64_t integer, uint64_t floatBits);
bool decodeResult(Decoder &decoder, uint64_t &integer, uint64_t &floatBits);

// Typed flat-API calls.  `kinds` describes each integer argument; buffers with
// ArgumentInput/ArgumentInputOutput carry bytes in `buffers`, while output
// buffers carry only their requested size.  The response returns one blob for
// each ArgumentOutput/ArgumentInputOutput slot, in argument order.
void encodeCallBuffers(Encoder &encoder, uint64_t handle, uint32_t slot,
                       const IntegerArguments &integers, const FloatArguments &floats,
                       const std::array<uint8_t, MaxIntegerArguments> &kinds,
                       const ArgumentBuffers &buffers, bool returnString,
                       bool returnInterface);
bool decodeCallBuffers(Decoder &decoder, uint64_t &handle, uint32_t &slot,
                       IntegerArguments &integers, FloatArguments &floats,
                       std::array<uint8_t, MaxIntegerArguments> &kinds,
                       ArgumentBuffers &buffers, bool &returnString,
                       bool &returnInterface);

void encodeBufferResult(Encoder &encoder, uint64_t integer, uint64_t floatBits,
                        const std::array<Bytes, MaxIntegerArguments> &outputs,
                        bool hasString, const std::string &stringResult,
                        uint64_t interfaceHandle);
bool decodeBufferResult(Decoder &decoder, uint64_t &integer, uint64_t &floatBits,
                        std::array<Bytes, MaxIntegerArguments> &outputs,
                        bool &hasString, std::string &stringResult,
                        uint64_t &interfaceHandle);

// One function type is used for every Steamworks method.  Grouping all
// integer-like arguments ahead of all FP arguments does not change which
// register each argument arrives in: on both x86_64 SysV and AArch64 AAPCS the
// two classes are allocated independently in declaration order.  The host
// replays exactly the same signature, so the callee sees the same registers as
// the guest caller intended.
//
// The two-word result covers both return register classes.  On x86_64 this
// struct is returned in RAX and XMM0; on AArch64 it is returned in x0 and d0.
// On i386 it is returned through a hidden pointer, which the generated guest
// trampoline handles automatically.  Methods that return aggregates by value
// still need a typed wrapper (see README.md).
struct GenericResult
{
    uint64_t integer;
    double floating;
};

using GenericFunction = GenericResult (*)(void *, uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, double, double, double,
                                          double, double, double, double, double);

} // namespace Wire

using Wire::GenericFunction;
using Wire::GenericResult;

} // namespace DarlingSteam

#endif
