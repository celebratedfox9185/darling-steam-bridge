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

#ifndef DARLING_STEAM_API_INTERNAL_H
#define DARLING_STEAM_API_INTERNAL_H

#include <cstdint>

#include "DarlingSteam/wire.h"

namespace DarlingSteam
{
GenericResult invoke(uint32_t slot, void *self, uint64_t a1, uint64_t a2, uint64_t a3,
                     uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                     double f1, double f2, double f3, double f4, double f5, double f6,
                     double f7, double f8);

struct BufferCallResult
{
    GenericResult value{0, 0.0};
    bool hasString = false;
    std::string stringValue;
    uint64_t interfaceHandle = 0;
};

// Typed flat-API calls use this instead of `invoke` when an argument is a
// pointer to memory or the method returns a string/interface pointer.  Output
// blobs are copied back into the matching caller buffers by the wrapper.
BufferCallResult invokeBuffers(uint32_t slot, void *self,
                               const Wire::IntegerArguments &integers,
                               const Wire::FloatArguments &floats,
                               const std::array<uint8_t, Wire::MaxIntegerArguments> &kinds,
                               const Wire::ArgumentBuffers &buffers, bool returnString,
                               bool returnInterface);

// Create (or reuse) a guest proxy for an interface pointer returned by the
// host.  `name` may be null; it is only used as a cache key.
void *wrapRemoteHandle(uint64_t handle, const char *name);

extern GenericFunction const trampolines[Wire::VtableSlots];
} // namespace DarlingSteam

#endif
