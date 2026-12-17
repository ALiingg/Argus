//! Fast Windows clipboard image/text export and PNG file saving.

use std::io::Cursor;
use std::path::PathBuf;
use std::time::Duration;

use image::{ImageEncoder, codecs::png::PngEncoder};
use windows::Win32::Foundation::{GlobalFree, HANDLE, HGLOBAL};
use windows::Win32::Graphics::Gdi::{BI_RGB, BITMAPINFOHEADER};
use windows::Win32::System::DataExchange::{
    CloseClipboard, EmptyClipboard, OpenClipboard, RegisterClipboardFormatW, SetClipboardData,
};
use windows::Win32::System::Memory::{GMEM_MOVEABLE, GlobalAlloc, GlobalLock, GlobalUnlock};
use windows::Win32::System::Ole::{CF_DIB, CF_UNICODETEXT};
use windows::core::w;

/// Encodes a tightly-packed top-down BGRA32 buffer into PNG bytes.
pub fn encode_png_from_bgra(width: u32, height: u32, bgra: &[u8]) -> Result<Vec<u8>, String> {
    if width == 0 || height == 0 || bgra.len() != (width as usize) * (height as usize) * 4 {
        return Err("invalid image buffer".into());
    }
    let mut rgba = vec![0u8; bgra.len()];
    for (src, dst) in bgra.chunks_exact(4).zip(rgba.chunks_exact_mut(4)) {
        dst[0] = src[2];
        dst[1] = src[1];
        dst[2] = src[0];
        dst[3] = src[3];
    }
    let mut out = Vec::with_capacity(bgra.len() / 4);
    let encoder = PngEncoder::new(Cursor::new(&mut out));
    encoder
        .write_image(&rgba, width, height, image::ExtendedColorType::Rgba8)
        .map_err(|e| e.to_string())?;
    Ok(out)
}

fn open_clipboard_retry() -> bool {
    for _ in 0..10 {
        if unsafe { OpenClipboard(None) }.is_ok() {
            return true;
        }
        std::thread::sleep(Duration::from_millis(15));
    }
    false
}

unsafe fn set_clipboard_bytes(format: u32, data: &[u8]) -> bool {
    let Ok(hmem) = (unsafe { GlobalAlloc(GMEM_MOVEABLE, data.len()) }) else {
        return false;
    };
    let ptr = unsafe { GlobalLock(hmem) };
    if ptr.is_null() {
        let _ = unsafe { GlobalFree(Some(hmem)) };
        return false;
    }
    unsafe {
        std::ptr::copy_nonoverlapping(data.as_ptr(), ptr.cast::<u8>(), data.len());
        let _ = GlobalUnlock(hmem);
        if SetClipboardData(format, Some(HANDLE(hmem.0))).is_err() {
            let _ = GlobalFree(Some(HGLOBAL(hmem.0)));
            return false;
        }
    }
    true
}

/// Copies a top-down BGRA32 image to the Windows clipboard in both `CF_DIB` (bottom-up for
/// universal app compatibility) and `"PNG"` format.
pub fn copy_bgra_image(width: u32, height: u32, bgra: &[u8]) -> Result<(), String> {
    if width == 0 || height == 0 || bgra.len() != (width as usize) * (height as usize) * 4 {
        return Err("invalid image buffer".into());
    }

    let header = BITMAPINFOHEADER {
        biSize: std::mem::size_of::<BITMAPINFOHEADER>() as u32,
        biWidth: width as i32,
        biHeight: height as i32, // bottom-up for universal compatibility (WeChat, QQ, Office, Paint)
        biPlanes: 1,
        biBitCount: 32,
        biCompression: BI_RGB.0,
        biSizeImage: bgra.len() as u32,
        ..Default::default()
    };
    let header_bytes = unsafe {
        std::slice::from_raw_parts(
            (&header as *const BITMAPINFOHEADER).cast::<u8>(),
            std::mem::size_of::<BITMAPINFOHEADER>(),
        )
    };
    let row_bytes = (width as usize) * 4;
    let mut dib = Vec::with_capacity(header_bytes.len() + bgra.len());
    dib.extend_from_slice(header_bytes);
    for row in (0..height as usize).rev() {
        let start = row * row_bytes;
        dib.extend_from_slice(&bgra[start..start + row_bytes]);
    }

    let png_bytes = encode_png_from_bgra(width, height, bgra).ok();

    if !open_clipboard_retry() {
        return Err("failed to open clipboard".into());
    }
    let ok = unsafe {
        let _ = EmptyClipboard();
        let dib_ok = set_clipboard_bytes(u32::from(CF_DIB.0), &dib);
        if let Some(ref png) = png_bytes {
            let png_fmt = RegisterClipboardFormatW(w!("PNG"));
            if png_fmt != 0 {
                let _ = set_clipboard_bytes(png_fmt, png);
            }
        }
        let _ = CloseClipboard();
        dib_ok
    };
    if ok {
        Ok(())
    } else {
        Err("failed to write clipboard image".into())
    }
}

/// Copies UTF-8 text to the Windows clipboard as `CF_UNICODETEXT`.
pub fn copy_text(text: &str) -> Result<(), String> {
    let mut wide: Vec<u16> = text.encode_utf16().collect();
    wide.push(0);
    let bytes = unsafe {
        std::slice::from_raw_parts(wide.as_ptr().cast::<u8>(), wide.len() * std::mem::size_of::<u16>())
    };
    if !open_clipboard_retry() {
        return Err("failed to open clipboard".into());
    }
    let ok = unsafe {
        let _ = EmptyClipboard();
        let res = set_clipboard_bytes(u32::from(CF_UNICODETEXT.0), bytes);
        let _ = CloseClipboard();
        res
    };
    if ok {
        Ok(())
    } else {
        Err("failed to write clipboard text".into())
    }
}

/// Default directory for saved screenshots (`%USERPROFILE%\Pictures\Screenshots` or `%USERPROFILE%\Pictures`).
pub fn default_screenshots_dir() -> PathBuf {
    if let Some(home) = std::env::var_os("USERPROFILE") {
        let pictures = PathBuf::from(home).join("Pictures");
        let screenshots = pictures.join("Screenshots");
        if screenshots.is_dir() {
            return screenshots;
        }
        if pictures.is_dir() {
            return pictures;
        }
    }
    std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."))
}

/// Generates a timestamped default filename such as `Argus_20261216_204512.png`.
pub fn default_filename() -> String {
    let now = time::OffsetDateTime::now_local().unwrap_or_else(|_| time::OffsetDateTime::now_utc());
    format!(
        "Argus_{:04}{:02}{:02}_{:02}{:02}{:02}.png",
        now.year(),
        u8::from(now.month()),
        now.day(),
        now.hour(),
        now.minute(),
        now.second(),
    )
}

/// Prompts the user with a native Save File dialog and writes PNG bytes.
/// Returns `Ok(Some(path))` if saved, `Ok(None)` if cancelled.
pub fn save_png_dialog(width: u32, height: u32, bgra: &[u8]) -> Result<Option<PathBuf>, String> {
    let png = encode_png_from_bgra(width, height, bgra)?;
    let dir = default_screenshots_dir();
    let name = default_filename();
    let Some(path) = rfd::FileDialog::new()
        .set_directory(&dir)
        .set_file_name(&name)
        .add_filter("PNG", &["png"])
        .save_file()
    else {
        return Ok(None);
    };
    std::fs::write(&path, png).map_err(|e| e.to_string())?;
    Ok(Some(path))
}
