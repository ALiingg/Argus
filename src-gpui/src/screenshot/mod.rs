//! Integrated screenshot & annotation suite: multi-monitor capture, smart window
//! snapping, 1:1 pixel magnifier & color picker, vector/mosaic/text/step
//! annotations, always-on-top floating pins, and offline Windows OCR.

pub mod annotate;
pub mod capture;
pub mod clipboard;
pub mod ocr;
pub mod overlay;
pub mod pin;

use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use tiny_skia::{FillRule, Paint, PathBuilder, PixmapMut, Stroke, Transform};
use windows::Win32::Foundation::{COLORREF, HWND, LPARAM, LRESULT, POINT, SIZE, WPARAM};
use windows::Win32::Graphics::Gdi::{
    AC_SRC_ALPHA, AC_SRC_OVER, BI_RGB, BITMAPINFO, BITMAPINFOHEADER, BLENDFUNCTION,
    CreateCompatibleDC, CreateDIBSection, DIB_RGB_COLORS, DeleteDC, DeleteObject, GetDC,
    MONITOR_DEFAULTTONEAREST, MONITORINFO, MonitorFromPoint, ReleaseDC, SelectObject,
};
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::UI::WindowsAndMessaging::{
    CreateWindowExW, DefWindowProcW, DestroyWindow, GetCursorPos, HWND_TOPMOST, RegisterClassExW,
    SW_SHOWNOACTIVATE, SWP_NOACTIVATE, SWP_NOMOVE, SWP_NOSIZE, SetWindowPos, ShowWindow,
    ULW_ALPHA, UpdateLayeredWindow, WNDCLASSEXW, WS_EX_LAYERED, WS_EX_NOACTIVATE,
    WS_EX_TOOLWINDOW, WS_EX_TOPMOST, WS_EX_TRANSPARENT, WS_POPUP,
};
use windows::core::w;

use annotate::{Rgb, draw_gdi_text};
use capture::RectI;

static SESSION_ACTIVE: AtomicBool = AtomicBool::new(false);

/// Starts an interactive screenshot overlay session on a dedicated UI thread.
/// No-op if a capture session is already open or if running in headless test mode.
pub fn start() {
    if gpui_kit::gpui::windows_system_pointer_ignored() {
        return;
    }
    if SESSION_ACTIVE
        .compare_exchange(false, true, Ordering::AcqRel, Ordering::Acquire)
        .is_err()
    {
        return;
    }
    let spawned = std::thread::Builder::new()
        .name("argus-screenshot".into())
        .spawn(|| {
            struct SessionGuard;
            impl Drop for SessionGuard {
                fn drop(&mut self) {
                    SESSION_ACTIVE.store(false, Ordering::Release);
                }
            }
            let _guard = SessionGuard;
            if let Err(payload) = std::panic::catch_unwind(overlay::run_overlay_session) {
                log::error!("screenshot overlay session panicked: {payload:?}");
            }
        });
    if spawned.is_err() {
        SESSION_ACTIVE.store(false, Ordering::Release);
    }
}

/// Shows a brief, non-activating, click-through floating pill notice near the bottom-center
/// of the monitor containing the cursor. Works even while Argus is hidden in the system tray.
pub fn show_pill_notice(message: &str) {
    let text = message.trim().to_string();
    if text.is_empty() || gpui_kit::gpui::windows_system_pointer_ignored() {
        return;
    }
    let _ = std::thread::Builder::new()
        .name("argus-capture-toast".into())
        .spawn(move || show_pill_notice_blocking(&text));
}

fn show_pill_notice_blocking(text: &str) {
    let char_w: i32 = text
        .chars()
        .map(|c| if c.is_ascii() { 8 } else { 15 })
        .sum();
    let w = (char_w + 36).clamp(140, 520);
    let h = 38;

    let mut cursor = POINT::default();
    let _ = unsafe { GetCursorPos(&mut cursor) };
    let mut mi = MONITORINFO {
        cbSize: std::mem::size_of::<MONITORINFO>() as u32,
        ..Default::default()
    };
    let (mon_x, mon_w, mon_bottom) = unsafe {
        let mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
        if windows::Win32::Graphics::Gdi::GetMonitorInfoW(mon, &mut mi).as_bool() {
            (
                mi.rcWork.left,
                mi.rcWork.right - mi.rcWork.left,
                mi.rcWork.bottom,
            )
        } else {
            (0, 1920, 1040)
        }
    };
    let pos_x = mon_x + (mon_w - w) / 2;
    let pos_y = mon_bottom - h - 44;

    let mut bgra = vec![0u8; (w * h * 4) as usize];
    if let Some(mut pixmap) = PixmapMut::from_bytes(&mut bgra, w as u32, h as u32) {
        let r = RectI::new(1, 1, w - 1, h - 1);
        let rad = 18.0f32;
        let x0 = r.left as f32;
        let y0 = r.top as f32;
        let x1 = r.right as f32;
        let y1 = r.bottom as f32;
        let mut pb = PathBuilder::new();
        pb.move_to(x0 + rad, y0);
        pb.line_to(x1 - rad, y0);
        pb.quad_to(x1, y0, x1, y0 + rad);
        pb.line_to(x1, y1 - rad);
        pb.quad_to(x1, y1, x1 - rad, y1);
        pb.line_to(x0 + rad, y1);
        pb.quad_to(x0, y1, x0, y1 - rad);
        pb.line_to(x0, y0 + rad);
        pb.quad_to(x0, y0, x0 + rad, y0);
        pb.close();
        if let Some(path) = pb.finish() {
            let mut fill = Paint::default();
            fill.set_color(Rgb::new(15, 23, 42).to_bgra_skia(236));
            fill.anti_alias = true;
            pixmap.fill_path(&path, &fill, FillRule::Winding, Transform::identity(), None);

            let mut border = Paint::default();
            border.set_color(Rgb::new(56, 189, 248).to_bgra_skia(210));
            border.anti_alias = true;
            pixmap.stroke_path(
                &path,
                &border,
                &Stroke {
                    width: 1.2,
                    ..Default::default()
                },
                Transform::identity(),
                None,
            );
        }
    }

    draw_gdi_text(
        &mut bgra,
        w,
        h,
        18,
        10,
        text,
        Rgb::new(248, 250, 252),
        15,
        RectI::new(8, 4, w - 8, h - 4),
    );

    unsafe {
        let hinst = GetModuleHandleW(None).unwrap_or_default();
        let wc = WNDCLASSEXW {
            cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
            lpfnWndProc: Some(toast_wnd_proc),
            hInstance: hinst.into(),
            lpszClassName: w!("ArgusCaptureToastClass"),
            ..Default::default()
        };
        let _ = RegisterClassExW(&wc);

        let Ok(hwnd) = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            w!("ArgusCaptureToastClass"),
            w!(""),
            WS_POPUP,
            pos_x,
            pos_y,
            w,
            h,
            None,
            None,
            Some(hinst.into()),
            None,
        ) else {
            return;
        };

        let screen_dc = GetDC(None);
        let mem_dc = CreateCompatibleDC(Some(screen_dc));
        let bmi = BITMAPINFO {
            bmiHeader: BITMAPINFOHEADER {
                biSize: std::mem::size_of::<BITMAPINFOHEADER>() as u32,
                biWidth: w,
                biHeight: -h,
                biPlanes: 1,
                biBitCount: 32,
                biCompression: BI_RGB.0,
                ..Default::default()
            },
            ..Default::default()
        };
        let mut bits: *mut std::ffi::c_void = std::ptr::null_mut();
        if let Ok(bmp) = CreateDIBSection(Some(mem_dc), &bmi, DIB_RGB_COLORS, &mut bits, None, 0)
            && !bmp.is_invalid()
            && !bits.is_null()
        {
            std::ptr::copy_nonoverlapping(bgra.as_ptr(), bits.cast::<u8>(), bgra.len());
            let prev = SelectObject(mem_dc, bmp.into());
            let dst_pt = POINT { x: pos_x, y: pos_y };
            let src_pt = POINT { x: 0, y: 0 };
            let size = SIZE { cx: w, cy: h };
            let blend = BLENDFUNCTION {
                BlendOp: AC_SRC_OVER as u8,
                BlendFlags: 0,
                SourceConstantAlpha: 255,
                AlphaFormat: AC_SRC_ALPHA as u8,
            };
            let _ = UpdateLayeredWindow(
                hwnd,
                Some(screen_dc),
                Some(&dst_pt),
                Some(&size),
                Some(mem_dc),
                Some(&src_pt),
                COLORREF(0),
                Some(&blend),
                ULW_ALPHA,
            );
            let _ = SetWindowPos(
                hwnd,
                Some(HWND_TOPMOST),
                0,
                0,
                0,
                0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE,
            );
            let _ = ShowWindow(hwnd, SW_SHOWNOACTIVATE);

            std::thread::sleep(Duration::from_millis(1850));

            let _ = SelectObject(mem_dc, prev);
            let _ = DeleteObject(bmp.into());
        }
        let _ = DeleteDC(mem_dc);
        let _ = ReleaseDC(None, screen_dc);
        let _ = DestroyWindow(hwnd);
    }
}

unsafe extern "system" fn toast_wnd_proc(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    unsafe { DefWindowProcW(hwnd, msg, wparam, lparam) }
}
