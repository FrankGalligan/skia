/*
 * Copyright 2026 Google LLC
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "src/codec/SkJpegRustCodec.h"

#include "include/core/SkData.h"
#include "include/core/SkStream.h"
#include "include/codec/SkCodecAnimation.h"
#include "include/private/SkEncodedInfo.h"
#include "src/codec/SkCodecPriv.h"
#include "src/codec/SkParseEncodedOrigin.h"
#include "src/core/SkStreamPriv.h"

#include <cstdint>
#include <utility>

#include "rust/jpeg_rust/FFI.rs.h"

std::unique_ptr<SkCodec> SkJpegRustCodec::MakeFromStream(std::unique_ptr<SkStream> stream, Result* result,
                                                       size_t maxDecodedBytes) {
    Result resultStorage;
    if (!result) {
        result = &resultStorage;
    }

    if (!stream) {
        *result = kInvalidInput;
        return nullptr;
    }

    // Buffer the whole stream
    sk_sp<SkData> inputData = SkStreamPriv::CopyStreamToData(stream.get());
    if (!inputData || inputData->isEmpty()) {
        *result = kIncompleteInput;
        return nullptr;
    }

    // Create the Rust decoder
    rust::Slice<const uint8_t> slice{inputData->bytes(), inputData->size()};
    rust::Box<skia_rust_jpeg::JpegRustDecoder> decoder = skia_rust_jpeg::create_decoder(slice);
    if (!decoder->is_valid()) {
        int error_code = decoder->get_error_code();
        if (error_code == 1) {
            *result = kIncompleteInput;
        } else {
            *result = kInvalidInput;
        }
        return nullptr;
    }

    // Get dimensions
    uint32_t width = 0;
    uint32_t height = 0;
    if (!decoder->get_dimensions(width, height)) {
        *result = kInvalidInput;
        return nullptr;
    }

    // Get color profile (ICC)
    std::unique_ptr<::SkCodecs::ColorProfile> colorProfile;
    rust::Slice<const uint8_t> icc_slice = decoder->get_icc();
    if (!icc_slice.empty()) {
        sk_sp<SkData> iccData = SkData::MakeWithCopy(icc_slice.data(), icc_slice.size());
        colorProfile = ::SkCodecs::ColorProfile::MakeICCProfile(std::move(iccData));
    }

    // Parse EXIF for orientation
    SkEncodedOrigin orientation = kDefault_SkEncodedOrigin;
    rust::Slice<const uint8_t> exif_slice = decoder->get_exif();
    if (!exif_slice.empty()) {
        sk_sp<SkData> exifData = SkData::MakeWithoutCopy(exif_slice.data(), exif_slice.size());
        SkParseEncodedOrigin(exifData->bytes(), exifData->size(), &orientation);
    }

    SkEncodedInfo::Color color = decoder->is_grayscale() ? SkEncodedInfo::kGray_Color
                                                         : SkEncodedInfo::kRGB_Color;
    SkEncodedInfo info = SkEncodedInfo::Make(width,
                                             height,
                                             color,
                                             SkEncodedInfo::kOpaque_Alpha,
                                             8,
                                             std::move(colorProfile));

    std::vector<uint8_t> inputBuffer(inputData->bytes(), inputData->bytes() + inputData->size());
    *result = kSuccess;
    return std::unique_ptr<SkCodec>(new SkJpegRustCodec(std::move(info), std::move(stream), std::move(decoder), std::move(inputBuffer), maxDecodedBytes, orientation));
}

SkJpegRustCodec::SkJpegRustCodec(SkEncodedInfo&& info, std::unique_ptr<SkStream> stream,
                                 rust::Box<skia_rust_jpeg::JpegRustDecoder> decoder,
                                 std::vector<uint8_t> inputBuffer,
                                 size_t maxDecodedBytes,
                                 SkEncodedOrigin origin)
    : SkCodec(std::move(info), skcms_PixelFormat_RGBA_8888, std::move(stream), origin)
    , fDecoder(std::move(decoder))
    , fInputBuffer(std::move(inputBuffer))
    , fMaxDecodedBytes(maxDecodedBytes) {
    rust::Slice<const uint8_t> slice{fInputBuffer.data(), fInputBuffer.size()};
    fDecoder->update_input_data(slice);
}

SkJpegRustCodec::~SkJpegRustCodec() = default;

bool SkJpegRustCodec::onRewind() {
    rust::Slice<const uint8_t> slice{fInputBuffer.data(), fInputBuffer.size()};
    rust::Box<skia_rust_jpeg::JpegRustDecoder> new_decoder = skia_rust_jpeg::create_decoder(slice);
    if (!new_decoder->is_valid()) {
        return false;
    }
    fDecoder = std::move(new_decoder);
    return true;
}

bool SkJpegRustCodec::conversionSupported(const SkImageInfo& dstInfo, bool srcIsOpaque, bool needsColorXform) {
    // Jpeg is always opaque
    if (dstInfo.alphaType() != kOpaque_SkAlphaType && dstInfo.alphaType() != kPremul_SkAlphaType && dstInfo.alphaType() != kUnpremul_SkAlphaType) {
        return false;
    }

    // We support RGBA and BGRA output formats directly from the Rust decoder.
    // Format mapping:
    // 2 -> RGBA
    // 3 -> BGRA
    switch (dstInfo.colorType()) {
        case kRGBA_8888_SkColorType:
        case kBGRA_8888_SkColorType:
            return true;
        default:
            return false;
    }
}

SkCodec::Result SkJpegRustCodec::onGetPixels(const SkImageInfo& dstInfo, void* dst, size_t dstRowBytes,
                                             const Options& options, int* rowsDecoded) {
    if (options.fSubset) {
        return kUnimplemented; // Subsets not supported yet
    }

    if (!this->updateInputBuffer()) {
        return kErrorInInput;
    }

    // Map Skia color type to Rust FFI format
    int32_t format = -1;
    switch (dstInfo.colorType()) {
        case kRGBA_8888_SkColorType:
            format = 2; // Rgba
            break;
        case kBGRA_8888_SkColorType:
            format = 3; // Bgra
            break;
        default:
            return kInvalidConversion;
    }

    uint32_t origWidth = this->dimensions().width();
    uint32_t origHeight = this->dimensions().height();
    uint32_t targetWidth = dstInfo.width();
    uint32_t targetHeight = dstInfo.height();

    uint32_t num = 8;
    bool found_match = false;
    for (uint32_t i = 1; i <= 8; ++i) {
        if ((origWidth * i + 7) / 8 == targetWidth &&
            (origHeight * i + 7) / 8 == targetHeight) {
            num = i;
            found_match = true;
            break;
        }
    }
    if (!found_match) {
        return kInvalidScale;
    }

    if (!fDecoder->set_scale_numerator(num)) {
        return kInternalError;
    }

    size_t pixelSize = 4; // RGBA/BGRA are 4 bytes
    size_t expectedRowBytes = targetWidth * pixelSize;

    if (dstRowBytes == expectedRowBytes) {
        rust::Slice<uint8_t> out_slice{static_cast<uint8_t*>(dst), dstRowBytes * targetHeight};
        int32_t decodeResult = fDecoder->decompress(out_slice, format);
        if (decodeResult == 0) {
            *rowsDecoded = targetHeight;
            return kSuccess;
        } else if (decodeResult == 1) {
            *rowsDecoded = 0;
            return kIncompleteInput;
        } else {
            return kErrorInInput;
        }
    } else {
        // Decode into temp buffer and copy
        std::unique_ptr<uint8_t[]> tempBuffer(new uint8_t[expectedRowBytes * targetHeight]);
        rust::Slice<uint8_t> out_slice{tempBuffer.get(), expectedRowBytes * targetHeight};
        int32_t decodeResult = fDecoder->decompress(out_slice, format);
        if (decodeResult != 0) {
            if (decodeResult == 1) {
                *rowsDecoded = 0;
                return kIncompleteInput;
            }
            return kErrorInInput;
        }

        for (uint32_t y = 0; y < targetHeight; ++y) {
            memcpy(static_cast<uint8_t*>(dst) + y * dstRowBytes, tempBuffer.get() + y * expectedRowBytes, expectedRowBytes);
        }
        *rowsDecoded = targetHeight;
        return kSuccess;
    }
}

SkISize SkJpegRustCodec::onGetScaledDimensions(float desiredScale) const {
    uint64_t original_bytes = static_cast<uint64_t>(this->dimensions().width()) *
                              this->dimensions().height() * 4;
    if (original_bytes <= fMaxDecodedBytes) {
        int max_h = 1;
        int max_v = 1;
        if (fDecoder->get_max_sampling_factors(max_h, max_v)) {
            int mcu_width = max_h * 8;
            int mcu_height = max_v * 8;
            if (this->dimensions().width() % mcu_width != 0 ||
                this->dimensions().height() % mcu_height != 0) {
                return this->dimensions();
            }
        }
    }

    unsigned int num;
    if (desiredScale >= 0.9375) {
        num = 8;
    } else if (desiredScale >= 0.8125) {
        num = 7;
    } else if (desiredScale >= 0.6875f) {
        num = 6;
    } else if (desiredScale >= 0.5625f) {
        num = 5;
    } else if (desiredScale >= 0.4375f) {
        num = 4;
    } else if (desiredScale >= 0.3125f) {
        num = 3;
    } else if (desiredScale >= 0.1875f) {
        num = 2;
    } else {
        num = 1;
    }
    int width = (this->dimensions().width() * num + 7) / 8;
    int height = (this->dimensions().height() * num + 7) / 8;
    return SkISize::Make(width, height);
}

bool SkJpegRustCodec::onDimensionsSupported(const SkISize& dim) {
    uint32_t origWidth = this->dimensions().width();
    uint32_t origHeight = this->dimensions().height();
    uint32_t targetWidth = dim.width();
    uint32_t targetHeight = dim.height();

    for (uint32_t i = 1; i <= 8; ++i) {
        if ((origWidth * i + 7) / 8 == targetWidth &&
            (origHeight * i + 7) / 8 == targetHeight) {
            return true;
        }
    }
    return false;
}

bool SkJpegRustCodec::onGetFrameInfo(int index, FrameInfo* info) const {
    if (index != 0) {
        return false;
    }
    if (info) {
        info->fRequiredFrame = SkCodec::kNoFrame;
        info->fDuration = 0;
        info->fFullyReceived = false;
        info->fAlphaType = this->getInfo().alphaType();
        info->fHasAlphaWithinBounds = info->fAlphaType != kOpaque_SkAlphaType;
        info->fDisposalMethod = SkCodecAnimation::DisposalMethod::kKeep;
        info->fBlend = SkCodecAnimation::Blend::kSrc;
        info->fFrameRect = SkIRect::MakeSize(this->dimensions());
    }
    return true;
}

bool SkJpegRustCodec::updateInputBuffer() {
    char buffer[4096];
    size_t bytesRead;
    bool new_data_read = false;
    size_t totalBytesRead = 0;
    do {
        bytesRead = this->stream()->read(buffer, sizeof(buffer));
        if (bytesRead > 0) {
            fInputBuffer.insert(fInputBuffer.end(), buffer, buffer + bytesRead);
            new_data_read = true;
            totalBytesRead += bytesRead;
        }
    } while (bytesRead > 0);


    if (new_data_read) {
        rust::Slice<const uint8_t> slice{fInputBuffer.data(), fInputBuffer.size()};
        bool update_ok = fDecoder->update_input_data(slice);
        return update_ok;
    }
    return true;
}

SkCodec::Result SkJpegRustCodec::onStartIncrementalDecode(const SkImageInfo& dstInfo,
                                                         void* dst,
                                                         size_t rowBytes,
                                                         const Options& options) {
    if (!this->updateInputBuffer()) {
        return kErrorInInput;
    }

    if (!fDecoder->is_streaming() && !fDecoder->is_progressive()) {
        bool has_eoi = false;
        if (fInputBuffer.size() >= 2) {
            has_eoi = fInputBuffer[fInputBuffer.size() - 2] == 0xFF &&
                      fInputBuffer[fInputBuffer.size() - 1] == 0xD9;
        }
        if (!has_eoi) {
            return kIncompleteInput;
        }
    }

    fDst = dst;
    fDstRowBytes = rowBytes;
    fDstInfo = dstInfo;
    fDecoderOptions = options;
    return kSuccess;
}

SkCodec::Result SkJpegRustCodec::onIncrementalDecode(int* rowsDecoded) {
    if (!this->updateInputBuffer()) {
        return kErrorInInput;
    }

    int rows = 0;
    Result result = this->onGetPixels(fDstInfo, fDst, fDstRowBytes, fDecoderOptions, &rows);
    if (rowsDecoded) {
        *rowsDecoded = rows;
    }
    return result;
}
