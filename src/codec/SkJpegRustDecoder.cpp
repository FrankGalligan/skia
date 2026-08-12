/*
 * Copyright 2026 Google LLC.
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "include/codec/SkJpegRustDecoder.h"

#include "include/core/SkData.h"
#include "include/core/SkStream.h"
#include "src/codec/SkJpegRustCodec.h"

#include <cstring>
#include <utility>

namespace SkJpegRustDecoder {

bool IsJpeg(const void* buff, size_t bytesRead) {
    constexpr uint8_t kJpegSig[] = {0xFF, 0xD8, 0xFF};
    return bytesRead >= sizeof(kJpegSig) && !memcmp(buff, kJpegSig, sizeof(kJpegSig));
}

std::unique_ptr<SkCodec> Decode(std::unique_ptr<SkStream> stream,
                                SkCodec::Result* result,
                                SkCodecs::DecodeContext ctx) {
    size_t maxDecodedBytes = std::numeric_limits<size_t>::max();
    if (ctx) {
        maxDecodedBytes = *static_cast<const size_t*>(ctx);
    }
    return SkJpegRustCodec::MakeFromStream(std::move(stream), result, maxDecodedBytes);
}

std::unique_ptr<SkCodec> Decode(sk_sp<const SkData> data,
                                SkCodec::Result* result,
                                SkCodecs::DecodeContext) {
    return Decode(SkMemoryStream::Make(std::move(data)), result);
}

}  // namespace SkJpegRustDecoder
