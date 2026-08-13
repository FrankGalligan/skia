// Copyright 2026 Google LLC
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use std::mem;

#[cxx::bridge(namespace = "skia_rust_jpeg")]
mod ffi {
    unsafe extern "C++" {
        include!("rust/common/SkStreamAdapter.h");
        #[namespace = "rust::stream"]
        type SkStreamAdapter = skia_rust_common::SkStreamAdapter;
    }

    extern "Rust" {
        type JpegRustDecoder;

        fn create_decoder(stream: UniquePtr<SkStreamAdapter>) -> Box<JpegRustDecoder>;
        fn is_valid(&self) -> bool;
        fn get_error_code(&self) -> i32;
        fn is_grayscale(&self) -> bool;
        fn get_dimensions(&self, width: &mut u32, height: &mut u32) -> bool;
        fn decompress(&mut self, out_buf: &mut [u8], format: i32) -> i32;
        fn get_exif(&self) -> &[u8];
        fn get_icc(&self) -> &[u8];
        fn set_scale_numerator(&mut self, numerator: u32) -> bool;
        fn read_more_data(&mut self) -> bool;
        fn has_eoi(&self) -> bool;
        fn is_progressive(&self) -> bool;
        fn is_streaming(&self) -> bool;
        fn get_max_sampling_factors(&self, max_h: &mut i32, max_v: &mut i32) -> bool;
    }
}

pub struct JpegRustDecoder {
    stream: cxx::UniquePtr<skia_rust_common::SkStreamAdapter>,
    data: Vec<u8>,
    decoder: Option<rust_jpeg::AdaptiveDecoder<'static>>,
    error_code: i32,
}

impl JpegRustDecoder {
    fn is_valid(&self) -> bool {
        self.decoder.is_some()
    }

    fn get_error_code(&self) -> i32 {
        self.error_code
    }

    fn has_eoi(&self) -> bool {
        if self.data.len() >= 2 {
            self.data[self.data.len() - 2] == 0xFF && self.data[self.data.len() - 1] == 0xD9
        } else {
            false
        }
    }

    fn is_grayscale(&self) -> bool {
        let Some(decoder) = &self.decoder else {
            return false;
        };
        match decoder {
            rust_jpeg::AdaptiveDecoder::Traditional(d) => d.parser.components.len() == 1,
            rust_jpeg::AdaptiveDecoder::Streaming(d) => d.parser.components.len() == 1,
        }
    }

    fn is_progressive(&self) -> bool {
        let Some(decoder) = &self.decoder else {
            return false;
        };
        match decoder {
            rust_jpeg::AdaptiveDecoder::Traditional(d) => d.parser.is_progressive,
            rust_jpeg::AdaptiveDecoder::Streaming(d) => d.parser.is_progressive,
        }
    }

    fn is_streaming(&self) -> bool {
        let Some(decoder) = &self.decoder else {
            return false;
        };
        matches!(decoder, rust_jpeg::AdaptiveDecoder::Streaming(_))
    }

    fn get_max_sampling_factors(&self, max_h: &mut i32, max_v: &mut i32) -> bool {
        let Some(decoder) = &self.decoder else {
            return false;
        };
        let components = match decoder {
            rust_jpeg::AdaptiveDecoder::Traditional(d) => &d.parser.components,
            rust_jpeg::AdaptiveDecoder::Streaming(d) => &d.parser.components,
        };
        if components.is_empty() {
            return false;
        }
        *max_h = components.iter().map(|c| c.h_samp).max().unwrap_or(1) as i32;
        *max_v = components.iter().map(|c| c.v_samp).max().unwrap_or(1) as i32;
        true
    }

    fn set_scale_numerator(&mut self, numerator: u32) -> bool {
        let Some(decoder) = &mut self.decoder else {
            return false;
        };
        let scale_factor = match numerator {
            8 => rust_jpeg::ScaleFactor::OneToOne,
            7 => rust_jpeg::ScaleFactor::SevenEighths,
            6 => rust_jpeg::ScaleFactor::ThreeQuarters,
            5 => rust_jpeg::ScaleFactor::FiveEighths,
            4 => rust_jpeg::ScaleFactor::Half,
            3 => rust_jpeg::ScaleFactor::ThreeEighths,
            2 => rust_jpeg::ScaleFactor::Quarter,
            1 => rust_jpeg::ScaleFactor::Eighth,
            _ => return false,
        };
        match decoder {
            rust_jpeg::AdaptiveDecoder::Traditional(d) => d.scale_factor = scale_factor,
            rust_jpeg::AdaptiveDecoder::Streaming(d) => d.set_scale_factor(scale_factor),
        }
        true
    }

    fn get_dimensions(&self, width: &mut u32, height: &mut u32) -> bool {
        let Some(decoder) = &self.decoder else {
            return false;
        };
        *width = match decoder {
            rust_jpeg::AdaptiveDecoder::Traditional(d) => d.width() as u32,
            rust_jpeg::AdaptiveDecoder::Streaming(d) => d.width() as u32,
        };
        *height = match decoder {
            rust_jpeg::AdaptiveDecoder::Traditional(d) => d.height() as u32,
            rust_jpeg::AdaptiveDecoder::Streaming(d) => d.height() as u32,
        };
        true
    }

    fn decompress(&mut self, out_buf: &mut [u8], format: i32) -> i32 {
        let Some(decoder) = &mut self.decoder else {
            return -5; // Custom error for invalid decoder
        };

        let pixel_format = match format {
            0 => rust_jpeg::PixelFormat::Rgb,
            1 => rust_jpeg::PixelFormat::Bgr,
            2 => rust_jpeg::PixelFormat::Rgba,
            3 => rust_jpeg::PixelFormat::Bgra,
            4 => rust_jpeg::PixelFormat::Cmyk,
            _ => return -2,
        };

        match decoder {
            rust_jpeg::AdaptiveDecoder::Traditional(d) => match d.decompress_to_slice(pixel_format, out_buf) {
                Ok(()) => 0,
                Err(e) => {
                    eprintln!("JETS_DEBUG: Rust Traditional decompress error: {:?}", e);
                    if e == rust_jpeg::JpegError::Suspended {
                        1
                    } else {
                        -4
                    }
                }
            },
            rust_jpeg::AdaptiveDecoder::Streaming(d) => match d.decompress_to_slice(pixel_format, out_buf) {
                Ok(()) => 0,
                Err(e) => {
                    eprintln!("JETS_DEBUG: Rust Streaming decompress error: {:?}", e);
                    if e == rust_jpeg::JpegError::Suspended {
                        1
                    } else {
                        -4
                    }
                }
            },
        }
    }

    fn get_exif(&self) -> &[u8] {
        let Some(decoder) = &self.decoder else {
            return &[];
        };
        let data = match decoder {
            rust_jpeg::AdaptiveDecoder::Traditional(d) => d.exif_data(),
            rust_jpeg::AdaptiveDecoder::Streaming(d) => d.exif_data(),
        };
        data.unwrap_or(&[])
    }

    fn get_icc(&self) -> &[u8] {
        let Some(decoder) = &self.decoder else {
            return &[];
        };
        let data = match decoder {
            rust_jpeg::AdaptiveDecoder::Traditional(d) => d.icc_data(),
            rust_jpeg::AdaptiveDecoder::Streaming(d) => d.icc_data(),
        };
        data.unwrap_or(&[])
    }

    fn read_more_data(&mut self) -> bool {
        use std::io::Read;
        let mut temp_buf = [0; 4096];
        let mut new_data_read = false;
        loop {
            match self.stream.read(&mut temp_buf) {
                Ok(0) => break,
                Ok(n) => {
                    self.data.extend_from_slice(&temp_buf[..n]);
                    new_data_read = true;
                }
                Err(e) => {
                    eprintln!("JETS_DEBUG: Rust FFI read error: {:?}", e);
                    return false;
                }
            }
        }

        if new_data_read {
            let static_data: &'static [u8] = unsafe { mem::transmute(self.data.as_slice()) };
            if let Some(ref mut d) = self.decoder {
                match d {
                    rust_jpeg::AdaptiveDecoder::Traditional(dec) => {
                         let mut new_d = rust_jpeg::Decoder::new(static_data);
                         if new_d.parser.parse_headers().is_ok() {
                             *dec = new_d;
                         }
                    }
                    rust_jpeg::AdaptiveDecoder::Streaming(dec) => {
                         dec.update_input_buffer(static_data);
                    }
                }
            }
        }
        true
    }
}

#[allow(unused_variables)]
pub fn create_decoder(mut stream: cxx::UniquePtr<skia_rust_common::SkStreamAdapter>) -> Box<JpegRustDecoder> {
    use std::io::Read;
    let mut data = Vec::new();
    let mut temp_buf = [0; 4096];
    loop {
        match stream.read(&mut temp_buf) {
            Ok(0) => break,
            Ok(n) => data.extend_from_slice(&temp_buf[..n]),
            Err(_) => return Box::new(JpegRustDecoder { stream, data, decoder: None, error_code: 2 }),
        }
    }

    let static_data: &'static [u8] = unsafe { mem::transmute(data.as_slice()) };

    let mut temp = rust_jpeg::Decoder::new(static_data);
    if let Err(e) = temp.parser.parse_headers() {
        let error_code = match e {
            rust_jpeg::JpegError::UnexpectedEof | rust_jpeg::JpegError::Suspended => 1,
            _ => 2,
        };
        return Box::new(JpegRustDecoder { stream, data, decoder: None, error_code });
    }

    let is_progressive = temp.parser.is_progressive;
    let width = temp.width();
    let height = temp.height();
    let mpix = (width * height) as f64 / 1_000_000.0;

    let is_444 = temp.parser.components.len() == 3
        && temp.parser.components[0].h_samp == 1
        && temp.parser.components[0].v_samp == 1
        && temp.parser.components[1].h_samp == 1
        && temp.parser.components[1].v_samp == 1
        && temp.parser.components[2].h_samp == 1
        && temp.parser.components[2].v_samp == 1;

    let is_420 = temp.parser.components.len() == 3
        && temp.parser.components[0].h_samp == 2
        && temp.parser.components[0].v_samp == 2
        && temp.parser.components[1].h_samp == 1
        && temp.parser.components[1].v_samp == 1
        && temp.parser.components[2].h_samp == 1
        && temp.parser.components[2].v_samp == 1;

    let is_supported_by_streaming = (temp.parser.components.len() == 1
        || is_444
        || is_420)
        && temp.parser.scan_components.len() == temp.parser.components.len();

    let use_streaming = !is_progressive
        && (is_444 || mpix >= 3.0)
        && temp.parser.components.len() <= 3
        && is_supported_by_streaming;

    let mut decoder = None;
    if use_streaming {
        if let Ok(d) = rust_jpeg::StreamingDecoder::new(static_data) {
            decoder = Some(rust_jpeg::AdaptiveDecoder::Streaming(d));
        }
    }
    if decoder.is_none() {
        let mut d = rust_jpeg::Decoder::new(static_data);
        if d.parser.parse_headers().is_ok() {
            decoder = Some(rust_jpeg::AdaptiveDecoder::Traditional(d));
        }
    }

    let error_code = if decoder.is_some() { 0 } else { 2 };
    Box::new(JpegRustDecoder { stream, data, decoder, error_code })
}


