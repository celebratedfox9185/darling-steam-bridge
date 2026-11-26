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

#include <cstring>
#include <iostream>
#include <iterator>
#include <string>

namespace
{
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

void testHeader()
{
    using namespace DarlingSteam::Wire;
    auto bytes = encodeHeader(Command::Call, 0x12345678, 0x1122334455667788ULL, 42);
    CHECK(bytes.size() == 24);
    Header header{};
    CHECK(decodeHeader(bytes.data(), bytes.size(), header));
    CHECK(header.magic == Magic);
    CHECK(header.version == Version);
    CHECK(header.command == static_cast<uint16_t>(Command::Call));
    CHECK(header.sequence == 0x12345678u);
    CHECK(header.token == 0x1122334455667788ULL);
    CHECK(header.size == 42u);

    bytes[0] ^= 0xff;
    CHECK(!decodeHeader(bytes.data(), bytes.size(), header));
    bytes[0] ^= 0xff;
    bytes[2] ^= 0xff; // version
    CHECK(!decodeHeader(bytes.data(), bytes.size(), header));
    CHECK(!decodeHeader(bytes.data(), bytes.size() - 1, header));
    CHECK(!decodeHeader(nullptr, 0, header));
}

void testScalars()
{
    using namespace DarlingSteam::Wire;
    Encoder encoder;
    encoder.putU8(0x12);
    encoder.putU16(0x3456);
    encoder.putU32(0x789abcdeu);
    encoder.putU64(0x0102030405060708ULL);
    encoder.putDouble(3.25);

    Decoder decoder(encoder.bytes().data(), encoder.bytes().size());
    uint8_t u8 = 0;
    uint16_t u16 = 0;
    uint32_t u32 = 0;
    uint64_t u64 = 0;
    double value = 0;
    CHECK(decoder.getU8(u8) && u8 == 0x12);
    CHECK(decoder.getU16(u16) && u16 == 0x3456);
    CHECK(decoder.getU32(u32) && u32 == 0x789abcdeu);
    CHECK(decoder.getU64(u64) && u64 == 0x0102030405060708ULL);
    CHECK(decoder.getDouble(value) && value == 3.25);
    CHECK(decoder.valid());
    CHECK(decoder.remaining() == 0);
    CHECK(!decoder.getU8(u8));
    CHECK(!decoder.valid());

    // Truncated scalar.
    Encoder doubleOnly;
    doubleOnly.putDouble(1.5);
    auto bytes = doubleOnly.bytes();
    bytes.pop_back();
    Decoder shortDecoder(bytes.data(), bytes.size());
    CHECK(!shortDecoder.getDouble(value));
}

void testStringsAndBlobs()
{
    using namespace DarlingSteam::Wire;
    Encoder encoder;
    encoder.putString("");
    encoder.putString(std::string("a\0b", 3));
    const uint8_t blob[]{1, 2, 3, 4};
    encoder.putBlob(blob, sizeof(blob));

    Decoder decoder(encoder.bytes().data(), encoder.bytes().size());
    std::string first = "x";
    std::string second;
    Bytes decoded;
    CHECK(decoder.getString(first) && first.empty());
    CHECK(decoder.getString(second) && second == std::string("a\0b", 3));
    CHECK(decoder.getBlob(decoded) && decoded == Bytes(std::begin(blob), std::end(blob)));
    CHECK(decoder.valid());

    // A declared length larger than the remaining bytes must be rejected.
    Encoder bad;
    bad.putU32(100);
    bad.putString("ab");
    Decoder badDecoder(bad.bytes().data(), bad.bytes().size());
    std::string unused;
    CHECK(!badDecoder.getString(unused));
    CHECK(!badDecoder.valid());

    Encoder badBlob;
    badBlob.putU32(100);
    badBlob.putBlob(blob, sizeof(blob));
    Decoder badBlobDecoder(badBlob.bytes().data(), badBlob.bytes().size());
    CHECK(!badBlobDecoder.getBlob(decoded));
}

void testCallsAndResults()
{
    using namespace DarlingSteam::Wire;
    IntegerArguments integers{{1, 2, 3, 4, 5, 6, 7, 8}};
    FloatArguments floats{{0x1111111111111111ULL, 0x2222222222222222ULL,
                           0x3333333333333333ULL, 0x4444444444444444ULL,
                           0x5555555555555555ULL, 0x6666666666666666ULL,
                           0x7777777777777777ULL, 0x8888888888888888ULL}};

    Encoder encoder;
    encodeCall(encoder, 99, 7, integers, floats);
    Decoder decoder(encoder.bytes().data(), encoder.bytes().size());
    uint64_t handle = 0;
    uint32_t slot = 0;
    IntegerArguments decodedIntegers{};
    FloatArguments decodedFloats{};
    CHECK(decodeCall(decoder, handle, slot, decodedIntegers, decodedFloats));
    CHECK(handle == 99 && slot == 7);
    CHECK(decodedIntegers == integers);
    CHECK(decodedFloats == floats);

    auto truncated = encoder.bytes();
    truncated.resize(truncated.size() - 1);
    Decoder shortDecoder(truncated.data(), truncated.size());
    CHECK(!decodeCall(shortDecoder, handle, slot, decodedIntegers, decodedFloats));

    Encoder result;
    encodeResult(result, 0xfeedfaceULL, 0x4008000000000000ULL); // 3.0
    Decoder resultDecoder(result.bytes().data(), result.bytes().size());
    uint64_t integer = 0, floatBits = 0;
    CHECK(decodeResult(resultDecoder, integer, floatBits));
    CHECK(integer == 0xfeedfaceULL);
    CHECK(floatBits == 0x4008000000000000ULL);
    result.bytes().resize(8);
    Decoder shortResult(result.bytes().data(), result.bytes().size());
    CHECK(!decodeResult(shortResult, integer, floatBits));
}

void testBufferCalls()
{
    using namespace DarlingSteam::Wire;
    IntegerArguments integers{{11, 0, 0, 44, 0, 0, 0, 0}};
    FloatArguments floats{{0x4008000000000000ULL, 0, 0, 0, 0, 0, 0, 0}};
    std::array<uint8_t, MaxIntegerArguments> kinds{};
    ArgumentBuffers buffers{};
    kinds[1] = ArgumentInput;
    buffers[1].kind = ArgumentInput;
    buffers[1].data = {'h', 'i', 0};
    buffers[1].size = static_cast<uint32_t>(buffers[1].data.size());
    kinds[2] = ArgumentOutput;
    buffers[2].kind = ArgumentOutput;
    buffers[2].size = 4;
    kinds[3] = ArgumentInputOutput;
    buffers[3].kind = ArgumentInputOutput;
    buffers[3].data = {9, 8};
    buffers[3].size = static_cast<uint32_t>(buffers[3].data.size());

    Encoder encoder;
    encodeCallBuffers(encoder, 7, 5, integers, floats, kinds, buffers, true, true);

    uint64_t handle = 0;
    uint32_t slot = 0;
    IntegerArguments decodedIntegers{};
    FloatArguments decodedFloats{};
    std::array<uint8_t, MaxIntegerArguments> decodedKinds{};
    ArgumentBuffers decodedBuffers{};
    bool returnString = false;
    bool returnInterface = false;
    Decoder decoder(encoder.bytes().data(), encoder.bytes().size());
    CHECK(decodeCallBuffers(decoder, handle, slot, decodedIntegers, decodedFloats, decodedKinds,
                            decodedBuffers, returnString, returnInterface));
    CHECK(handle == 7 && slot == 5);
    CHECK(decodedIntegers == integers);
    CHECK(decodedFloats == floats);
    CHECK(decodedKinds == kinds);
    CHECK(decodedBuffers[1].data == buffers[1].data);
    CHECK(decodedBuffers[2].size == 4 && decodedBuffers[2].data.empty());
    CHECK(decodedBuffers[3].data == buffers[3].data);
    CHECK(returnString && returnInterface);

    std::array<Bytes, MaxIntegerArguments> outputs{};
    outputs[2] = {1, 2, 3, 4};
    outputs[3] = {5, 6};
    Encoder result;
    encodeBufferResult(result, 0xfeedULL, 0x4008000000000000ULL, outputs, true, "name", 99);

    uint64_t integer = 0;
    uint64_t floatBits = 0;
    std::array<Bytes, MaxIntegerArguments> decodedOutputs{};
    bool hasString = false;
    std::string stringResult;
    uint64_t interfaceHandle = 0;
    Decoder resultDecoder(result.bytes().data(), result.bytes().size());
    CHECK(decodeBufferResult(resultDecoder, integer, floatBits, decodedOutputs, hasString,
                             stringResult, interfaceHandle));
    CHECK(integer == 0xfeedULL && floatBits == 0x4008000000000000ULL);
    CHECK(decodedOutputs[2] == outputs[2] && decodedOutputs[3] == outputs[3]);
    CHECK(hasString && stringResult == "name" && interfaceHandle == 99);

    // Invalid argument kinds and oversized buffers must be rejected.
    Encoder invalid = encoder;
    auto bytes = invalid.bytes();
    size_t kindsOffset = 8 + 4 + 8 * 8 + 8 * 8;
    bytes[kindsOffset + 1] = 99;
    Decoder invalidDecoder(bytes.data(), bytes.size());
    CHECK(!decodeCallBuffers(invalidDecoder, handle, slot, decodedIntegers, decodedFloats,
                             decodedKinds, decodedBuffers, returnString, returnInterface));

    Encoder oversized;
    IntegerArguments noIntegers{};
    FloatArguments noFloats{};
    std::array<uint8_t, MaxIntegerArguments> oneInput{};
    ArgumentBuffers bigBuffers{};
    oneInput[0] = ArgumentInput;
    bigBuffers[0].kind = ArgumentInput;
    bigBuffers[0].data.resize(MaxBufferBytes + 1);
    bigBuffers[0].size = static_cast<uint32_t>(bigBuffers[0].data.size());
    encodeCallBuffers(oversized, 1, 0, noIntegers, noFloats, oneInput, bigBuffers, false, false);
    Decoder bigDecoder(oversized.bytes().data(), oversized.bytes().size());
    CHECK(!decodeCallBuffers(bigDecoder, handle, slot, decodedIntegers, decodedFloats,
                             decodedKinds, decodedBuffers, returnString, returnInterface));
}

void testProtocolConstants()
{
    using namespace DarlingSteam::Wire;
    // The wire format is a compatibility boundary; changing these values
    // requires bumping Version.
    CHECK(Version == 2);
    CHECK(static_cast<uint16_t>(Command::Ping) == 1);
    CHECK(static_cast<uint16_t>(Command::Call) == 3);
    CHECK(static_cast<uint16_t>(Command::CheckInterfaces) == 7);
    CHECK(static_cast<uint16_t>(Command::CallBuffers) == 8);
    CHECK(MaxIntegerArguments == 8);
    CHECK(MaxFloatArguments == 8);
    CHECK(VtableSlots == 128);
}
} // namespace

int main()
{
    testHeader();
    testScalars();
    testStringsAndBlobs();
    testCallsAndResults();
    testBufferCalls();
    testProtocolConstants();
    if (failures != 0)
        return 1;
    std::cout << "steam_wire: PASS\n";
    return 0;
}
