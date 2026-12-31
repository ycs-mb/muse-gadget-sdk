/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/* The Noise session as muse_chat_session.cpp uses it: keeps what's sent up instead of encrypting it. */
#pragma once

#include <string>

#include <xplat/noise/core/ServiceCodec.h>

namespace musegadgets::noise::core {

class PsaCryptoBackend;

enum class InboundFrameStatus { NeedMore, Complete };

struct ClientSessionInboundResult {
    InboundFrameStatus frame_status{ InboundFrameStatus::NeedMore };
    Status status;
    DecodedServiceFrame frame;
    bool ok() const { return status.ok(); }
};

class ClientSession {
public:
    static constexpr size_t kMaxOutboundWebSocketPayloadSize = 1024;

    std::string body;            /* the note's request so far */
    bool ended = false;          /* its last chunk went up */
    bool fail_last = false;      /* the connection breaks on that chunk */
    void (*on_last)() = nullptr; /* runs while that chunk goes up */

    explicit ClientSession(PsaCryptoBackend &) { }
    bool isEstablished() const { return true; }
    bool HasOutboundWebSocketPayload() const { return false; }
    StatusWithSize WriteHandshakeMessage1(ByteSpan) { return StatusWithSize(); }
    Status ReadHandshakeMessage2(ConstByteSpan, ByteSpan, size_t &) { return Status(); }
    StatusWithSize WriteHandshakeMessage3(ConstByteSpan, ByteSpan) { return StatusWithSize(); }
    StatusWithSize WriteNextOutboundWebSocketPayload(ByteSpan) { return StatusWithSize(); }
    StatusWithSize StartOutboundReset(ServiceType, int64_t, ResetView, ByteSpan, ByteSpan) { return StatusWithSize(); }
    StatusWithSize StartOutboundApplicationRequest(ServiceType, int64_t, ApplicationRequestView, ByteSpan, ByteSpan)
    {
        body.clear();
        ended = false;
        return StatusWithSize();
    }
    StatusWithSize StartOutboundBodyChunk(ServiceType, int64_t, BodyChunkView chunk, ByteSpan, ByteSpan)
    {
        if (chunk.end_body) {
            if (on_last) {
                on_last();
            }
            if (fail_last) {
                return StatusWithSize(Status::Unavailable(), 0);
            }
            ended = true;
        }
        body.append(reinterpret_cast<const char *>(chunk.data.data()), chunk.data.size());
        return StatusWithSize();
    }
    ClientSessionInboundResult ProcessInboundWebSocketPayload(ConstByteSpan, ByteSpan, ByteSpan, Span<HeaderView>)
    {
        return {};
    }
};

}
