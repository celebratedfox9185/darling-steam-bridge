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
#include <limits>

namespace DarlingSteam
{
namespace Wire
{
namespace
{
void appendU16(Bytes &bytes, uint16_t value)
{
    bytes.push_back(static_cast<uint8_t>(value));
    bytes.push_back(static_cast<uint8_t>(value >> 8));
}

void appendU32(Bytes &bytes, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
}

void appendU64(Bytes &bytes, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i)
        bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
}
} // namespace

void Encoder::putU8(uint8_t value)
{
    m_bytes.push_back(value);
}

void Encoder::putU16(uint16_t value)
{
    appendU16(m_bytes, value);
}

void Encoder::putU32(uint32_t value)
{
    appendU32(m_bytes, value);
}

void Encoder::putU64(uint64_t value)
{
    appendU64(m_bytes, value);
}

void Encoder::putDouble(double value)
{
    uint64_t bits;
    static_assert(sizeof(bits) == sizeof(value), "unexpected double size");
    std::memcpy(&bits, &value, sizeof(bits));
    putU64(bits);
}

void Encoder::putString(const std::string &value)
{
    if (value.size() > std::numeric_limits<uint32_t>::max())
    {
        m_bytes.clear();
        return;
    }
    putBlob(value.data(), value.size());
}

void Encoder::putBlob(const void *data, size_t size)
{
    if (size > std::numeric_limits<uint32_t>::max() || (size != 0 && data == nullptr))
    {
        m_bytes.clear();
        return;
    }
    putU32(static_cast<uint32_t>(size));
    if (size == 0)
        return;
    const auto *bytes = static_cast<const uint8_t *>(data);
    m_bytes.insert(m_bytes.end(), bytes, bytes + size);
}

Decoder::Decoder(const uint8_t *data, size_t size)
    : m_data(data), m_size(size), m_offset(0), m_valid(data != nullptr || size == 0)
{
}

bool Decoder::take(void *data, size_t size)
{
    if (!m_valid || size > remaining())
    {
        m_valid = false;
        return false;
    }
    if (size != 0)
        std::memcpy(data, m_data + m_offset, size);
    m_offset += size;
    return true;
}

bool Decoder::getU8(uint8_t &value)
{
    return take(&value, sizeof(value));
}

bool Decoder::getU16(uint16_t &value)
{
    uint8_t bytes[2];
    if (!take(bytes, sizeof(bytes)))
        return false;
    value = static_cast<uint16_t>(bytes[0]) | static_cast<uint16_t>(bytes[1]) << 8;
    return true;
}

bool Decoder::getU32(uint32_t &value)
{
    uint8_t bytes[4];
    if (!take(bytes, sizeof(bytes)))
        return false;
    value = 0;
    for (unsigned i = 0; i < 4; ++i)
        value |= static_cast<uint32_t>(bytes[i]) << (i * 8);
    return true;
}

bool Decoder::getU64(uint64_t &value)
{
    uint8_t bytes[8];
    if (!take(bytes, sizeof(bytes)))
        return false;
    value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value |= static_cast<uint64_t>(bytes[i]) << (i * 8);
    return true;
}

bool Decoder::getDouble(double &value)
{
    uint64_t bits;
    if (!getU64(bits))
        return false;
    static_assert(sizeof(bits) == sizeof(value), "unexpected double size");
    std::memcpy(&value, &bits, sizeof(value));
    return true;
}

bool Decoder::getString(std::string &value)
{
    uint32_t size;
    if (!getU32(size) || size > remaining())
    {
        m_valid = false;
        return false;
    }
    value.assign(reinterpret_cast<const char *>(m_data + m_offset), size);
    m_offset += size;
    return true;
}

bool Decoder::getBlob(Bytes &value)
{
    uint32_t size;
    if (!getU32(size) || size > remaining())
    {
        m_valid = false;
        return false;
    }
    value.assign(m_data + m_offset, m_data + m_offset + size);
    m_offset += size;
    return true;
}

bool Decoder::getBlob(void *data, size_t size)
{
    return take(data, size);
}

Bytes encodeHeader(Command command, uint32_t sequence, uint64_t token, uint32_t payloadSize)
{
    Bytes bytes;
    bytes.reserve(24);
    appendU32(bytes, Magic);
    appendU16(bytes, Version);
    appendU16(bytes, static_cast<uint16_t>(command));
    appendU32(bytes, sequence);
    appendU64(bytes, token);
    appendU32(bytes, payloadSize);
    return bytes;
}

bool decodeHeader(const uint8_t *data, size_t size, Header &header)
{
    Decoder decoder(data, size);
    uint16_t version, command;
    if (!decoder.getU32(header.magic) || !decoder.getU16(version) ||
        !decoder.getU16(command) || !decoder.getU32(header.sequence) ||
        !decoder.getU64(header.token) || !decoder.getU32(header.size) ||
        !decoder.valid())
        return false;
    if (header.magic != Magic || version != Version)
        return false;
    header.version = version;
    header.command = command;
    return true;
}

void encodeCall(Encoder &encoder, uint64_t handle, uint32_t slot,
                const IntegerArguments &integers, const FloatArguments &floats)
{
    encoder.putU64(handle);
    encoder.putU32(slot);
    for (uint64_t value : integers)
        encoder.putU64(value);
    for (uint64_t value : floats)
        encoder.putU64(value);
}

bool decodeCall(Decoder &decoder, uint64_t &handle, uint32_t &slot,
                IntegerArguments &integers, FloatArguments &floats)
{
    if (!decoder.getU64(handle) || !decoder.getU32(slot))
        return false;
    for (auto &value : integers)
        if (!decoder.getU64(value))
            return false;
    for (auto &value : floats)
        if (!decoder.getU64(value))
            return false;
    return true;
}

void encodeResult(Encoder &encoder, uint64_t integer, uint64_t floatBits)
{
    encoder.putU64(integer);
    encoder.putU64(floatBits);
}

bool decodeResult(Decoder &decoder, uint64_t &integer, uint64_t &floatBits)
{
    return decoder.getU64(integer) && decoder.getU64(floatBits) && decoder.valid();
}

void encodeCallBuffers(Encoder &encoder, uint64_t handle, uint32_t slot,
                       const IntegerArguments &integers, const FloatArguments &floats,
                       const std::array<uint8_t, MaxIntegerArguments> &kinds,
                       const ArgumentBuffers &buffers, bool returnString,
                       bool returnInterface)
{
    encoder.putU64(handle);
    encoder.putU32(slot);
    for (uint64_t value : integers)
        encoder.putU64(value);
    for (uint64_t value : floats)
        encoder.putU64(value);
    for (uint8_t kind : kinds)
        encoder.putU8(kind);
    for (size_t i = 0; i < kinds.size(); ++i)
    {
        if (kinds[i] == ArgumentInput || kinds[i] == ArgumentInputOutput)
            encoder.putBlob(buffers[i].data.data(), buffers[i].data.size());
        else
            encoder.putU32(buffers[i].size);
    }
    encoder.putU8(returnString ? 1 : 0);
    encoder.putU8(returnInterface ? 1 : 0);
}

bool decodeCallBuffers(Decoder &decoder, uint64_t &handle, uint32_t &slot,
                       IntegerArguments &integers, FloatArguments &floats,
                       std::array<uint8_t, MaxIntegerArguments> &kinds,
                       ArgumentBuffers &buffers, bool &returnString,
                       bool &returnInterface)
{
    if (!decoder.getU64(handle) || !decoder.getU32(slot))
        return false;
    for (auto &value : integers)
        if (!decoder.getU64(value))
            return false;
    for (auto &value : floats)
        if (!decoder.getU64(value))
            return false;
    for (auto &kind : kinds)
    {
        if (!decoder.getU8(kind) || kind > ArgumentInputOutput)
            return false;
    }

    for (size_t i = 0; i < kinds.size(); ++i)
    {
        auto &buffer = buffers[i];
        buffer.kind = kinds[i];
        buffer.size = 0;
        buffer.data.clear();
        if (kinds[i] == ArgumentInput || kinds[i] == ArgumentInputOutput)
        {
            if (!decoder.getBlob(buffer.data) || buffer.data.size() > MaxBufferBytes)
                return false;
            buffer.size = static_cast<uint32_t>(buffer.data.size());
        }
        else if (kinds[i] == ArgumentOutput)
        {
            if (!decoder.getU32(buffer.size) || buffer.size > MaxBufferBytes)
                return false;
        }
        else
        {
            // Scalar slots carry a zero length so the encoding stays fixed
            // width and malformed requests are easier to reject.
            uint32_t ignored = 0;
            if (!decoder.getU32(ignored))
                return false;
        }
    }

    uint8_t stringFlag = 0;
    uint8_t interfaceFlag = 0;
    if (!decoder.getU8(stringFlag) || !decoder.getU8(interfaceFlag) ||
        stringFlag > 1 || interfaceFlag > 1)
        return false;
    returnString = stringFlag != 0;
    returnInterface = interfaceFlag != 0;
    return decoder.valid();
}

void encodeBufferResult(Encoder &encoder, uint64_t integer, uint64_t floatBits,
                        const std::array<Bytes, MaxIntegerArguments> &outputs,
                        bool hasString, const std::string &stringResult,
                        uint64_t interfaceHandle)
{
    encoder.putU64(integer);
    encoder.putU64(floatBits);

    // Encode every slot so an empty output buffer is distinguishable from a
    // missing one without needing the request's kind array here.
    encoder.putU8(static_cast<uint8_t>(outputs.size()));
    for (const auto &output : outputs)
        encoder.putBlob(output.data(), output.size());

    encoder.putU8(hasString ? 1 : 0);
    encoder.putBlob(stringResult.data(), stringResult.size());
    encoder.putU64(interfaceHandle);
}

bool decodeBufferResult(Decoder &decoder, uint64_t &integer, uint64_t &floatBits,
                        std::array<Bytes, MaxIntegerArguments> &outputs,
                        bool &hasString, std::string &stringResult,
                        uint64_t &interfaceHandle)
{
    if (!decoder.getU64(integer) || !decoder.getU64(floatBits))
        return false;
    uint8_t count = 0;
    if (!decoder.getU8(count) || count > MaxIntegerArguments)
        return false;
    for (uint8_t i = 0; i < count; ++i)
        if (!decoder.getBlob(outputs[i]))
            return false;
    for (uint8_t i = count; i < MaxIntegerArguments; ++i)
        outputs[i].clear();

    uint8_t stringFlag = 0;
    Bytes stringBytes;
    if (!decoder.getU8(stringFlag) || stringFlag > 1 || !decoder.getBlob(stringBytes) ||
        !decoder.getU64(interfaceHandle) || !decoder.valid())
        return false;
    stringResult.assign(stringBytes.begin(), stringBytes.end());
    hasString = stringFlag != 0;
    return true;
}

} // namespace Wire
} // namespace DarlingSteam
