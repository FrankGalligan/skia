/*
 * Copyright 2026 Google LLC
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */
#ifndef SkJpegRustCodec_DEFINED
#define SkJpegRustCodec_DEFINED

#include "include/codec/SkCodec.h"
#include "include/codec/SkEncodedImageFormat.h"
#include "include/core/SkSize.h"
#include "include/core/SkTypes.h"
#include "include/private/SkEncodedInfo.h"

#include <memory>
#include "rust/jpeg_rust/FFI.rs.h"

class SkStream;

#include <vector>

class SkJpegRustCodec final : public SkCodec {
public:
    static std::unique_ptr<SkCodec> MakeFromStream(std::unique_ptr<SkStream>, Result*,
                                                   size_t maxDecodedBytes = std::numeric_limits<size_t>::max());

    ~SkJpegRustCodec() override;

protected:
    Result onGetPixels(const SkImageInfo& dstInfo, void* dst, size_t dstRowBytes, const Options&,
                       int*) override;

    SkEncodedImageFormat onGetEncodedFormat() const override {
        return SkEncodedImageFormat::kJPEG;
    }

    SkISize onGetScaledDimensions(float desiredScale) const override;
    bool onDimensionsSupported(const SkISize&) override;
    bool onGetFrameInfo(int, FrameInfo*) const override;

    bool onRewind() override;

    bool conversionSupported(const SkImageInfo&, bool, bool) override;

    bool onSupportsIncrementalDecode(const SkImageInfo&) override { return true; }

    Result onStartIncrementalDecode(const SkImageInfo& dstInfo, void* dst, size_t rowBytes,
                                    const Options&) override;
    Result onIncrementalDecode(int* rowsDecoded) override;

private:
    SkJpegRustCodec(SkEncodedInfo&& info, std::unique_ptr<SkStream> stream,
                    rust::Box<skia_rust_jpeg::JpegRustDecoder> decoder,
                    std::vector<uint8_t> inputBuffer,
                    size_t maxDecodedBytes,
                    SkEncodedOrigin origin);

    bool updateInputBuffer();

    rust::Box<skia_rust_jpeg::JpegRustDecoder> fDecoder;
    std::vector<uint8_t> fInputBuffer;

    void* fDst = nullptr;
    size_t fDstRowBytes = 0;
    SkImageInfo fDstInfo;
    Options fDecoderOptions;
    size_t fMaxDecodedBytes;
};

#endif
