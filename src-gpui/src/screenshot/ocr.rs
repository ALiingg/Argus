//! Offline OCR backed by the built-in Windows WinRT `OcrEngine`.

use windows::Graphics::Imaging::{BitmapAlphaMode, BitmapPixelFormat, SoftwareBitmap};
use windows::Media::Ocr::OcrEngine;
use windows::Storage::Streams::DataWriter;
use windows::Win32::System::WinRT::{RO_INIT_MULTITHREADED, RoInitialize, RoUninitialize};

/// Recognizes text from a top-down BGRA32 image buffer using Windows' offline OCR engine.
/// Automatically upscales small crops to improve single-line text accuracy.
pub fn recognize_bgra(width: u32, height: u32, bgra: &[u8]) -> Result<String, String> {
    if width == 0 || height == 0 || bgra.len() != (width as usize) * (height as usize) * 4 {
        return Err("invalid image buffer".into());
    }

    // Small single-line crops recognize significantly better at 2x resolution.
    let (ocr_w, ocr_h, owned);
    let pixels: &[u8] = if width < 600 && height < 140 {
        ocr_w = width * 2;
        ocr_h = height * 2;
        owned = upscale_2x_bgra(width as usize, height as usize, bgra);
        &owned
    } else {
        ocr_w = width;
        ocr_h = height;
        bgra
    };

    let init_ok = unsafe { RoInitialize(RO_INIT_MULTITHREADED) }.is_ok();
    let res = recognize_inner(ocr_w, ocr_h, pixels);
    if init_ok {
        unsafe {
            RoUninitialize();
        }
    }
    res
}

fn recognize_inner(width: u32, height: u32, bgra: &[u8]) -> Result<String, String> {
    let engine = match OcrEngine::TryCreateFromUserProfileLanguages() {
        Ok(engine) => engine,
        Err(_) => {
            let langs = OcrEngine::AvailableRecognizerLanguages().map_err(|e| e.to_string())?;
            if langs.Size().unwrap_or(0) == 0 {
                return Err("no Windows OCR language packs installed".into());
            }
            let first = langs.GetAt(0).map_err(|e| e.to_string())?;
            OcrEngine::TryCreateFromLanguage(&first).map_err(|e| e.to_string())?
        }
    };

    let writer = DataWriter::new().map_err(|e| e.to_string())?;
    writer.WriteBytes(bgra).map_err(|e| e.to_string())?;
    let buffer = writer.DetachBuffer().map_err(|e| e.to_string())?;
    let bitmap = SoftwareBitmap::CreateCopyFromBuffer(
        &buffer,
        BitmapPixelFormat::Bgra8,
        width as i32,
        height as i32,
    )
    .map_err(|e| e.to_string())?;
    let converted = SoftwareBitmap::ConvertWithAlpha(
        &bitmap,
        BitmapPixelFormat::Bgra8,
        BitmapAlphaMode::Premultiplied,
    )
    .unwrap_or(bitmap);

    let result = engine
        .RecognizeAsync(&converted)
        .map_err(|e| e.to_string())?
        .join()
        .map_err(|e| e.to_string())?;

    let lines = result.Lines().map_err(|e| e.to_string())?;
    let count = lines.Size().unwrap_or(0);
    let mut out = Vec::with_capacity(count as usize);
    for idx in 0..count {
        if let Ok(line) = lines.GetAt(idx)
            && let Ok(text) = line.Text()
        {
            let s = text.to_string_lossy();
            let trimmed = s.trim();
            if !trimmed.is_empty() {
                out.push(trimmed.to_string());
            }
        }
    }
    Ok(out.join("\r\n"))
}

fn upscale_2x_bgra(w: usize, h: usize, src: &[u8]) -> Vec<u8> {
    let dw = w * 2;
    let dh = h * 2;
    let mut dst = vec![0u8; dw * dh * 4];
    for y in 0..h {
        for x in 0..w {
            let s = (y * w + x) * 4;
            let px = &src[s..s + 4];
            let d00 = ((y * 2) * dw + (x * 2)) * 4;
            let d01 = d00 + 4;
            let d10 = ((y * 2 + 1) * dw + (x * 2)) * 4;
            let d11 = d10 + 4;
            dst[d00..d00 + 4].copy_from_slice(px);
            dst[d01..d01 + 4].copy_from_slice(px);
            dst[d10..d10 + 4].copy_from_slice(px);
            dst[d11..d11 + 4].copy_from_slice(px);
        }
    }
    dst
}
