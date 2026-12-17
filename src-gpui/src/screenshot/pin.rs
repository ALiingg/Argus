//! Snipaste-style always-on-top floating pinned screenshot windows.
//!
//! All pinned windows share a dedicated Win32 message-loop thread so they stay
//! alive even while the main Argus window is minimized to the system tray.

use std::collections::HashMap;
use std::sync::{Mutex, OnceLock};

use argus_core::tr;
use windows::Win32::Foundation::{COLORREF, HWND, LPARAM, LRESULT, POINT, RECT, WPARAM};
use windows::Win32::Graphics::Gdi::{
    BI_RGB, BITMAPINFO, BITMAPINFOHEADER, BeginPaint, CreateSolidBrush, DIB_RGB_COLORS,
    DeleteObject, EndPaint, FillRect, HALFTONE, InvalidateRect, PAINTSTRUCT, SRCCOPY,
    SetBrushOrgEx, SetStretchBltMode, StretchDIBits,
};
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::UI::Input::KeyboardAndMouse::{
    GetAsyncKeyState, ReleaseCapture, SetCapture, VK_CONTROL, VK_ESCAPE,
};
use windows::Win32::UI::WindowsAndMessaging::{
    AppendMenuW, CreatePopupMenu, CreateWindowExW, DefWindowProcW, DestroyMenu, DestroyWindow,
    DispatchMessageW, GWLP_USERDATA, GetCursorPos, GetMessageW, GetWindowLongPtrW, GetWindowRect,
    HWND_MESSAGE, HWND_TOPMOST, IDC_SIZEALL, LoadCursorW, LWA_ALPHA, MF_CHECKED, MF_SEPARATOR,
    MF_STRING, MSG, PM_NOREMOVE, PeekMessageW, PostMessageW, RegisterClassExW, SW_SHOW,
    SWP_NOACTIVATE, SWP_NOMOVE, SWP_NOSIZE, SetCursor, SetForegroundWindow,
    SetLayeredWindowAttributes, SetWindowLongPtrW, SetWindowPos, ShowWindow, TPM_RETURNCMD,
    TPM_RIGHTBUTTON, TrackPopupMenu, TranslateMessage, WM_APP, WM_DESTROY, WM_ERASEBKGND,
    WM_KEYDOWN, WM_LBUTTONDBLCLK, WM_LBUTTONDOWN, WM_LBUTTONUP, WM_MBUTTONDOWN, WM_MOUSEMOVE,
    WM_MOUSEWHEEL, WM_PAINT, WM_RBUTTONUP, WM_SETCURSOR, WNDCLASSEXW, WS_EX_LAYERED,
    WS_EX_TOOLWINDOW, WS_EX_TOPMOST, WS_POPUP,
};
use windows::core::{PCWSTR, w};

use super::{clipboard, ocr, show_pill_notice};

const WM_SPAWN_PIN: u32 = WM_APP + 0x60;
const WM_CLOSE_ALL_PINS: u32 = WM_APP + 0x61;

const BORDER_PX: i32 = 2;

const CMD_COPY: i32 = 1;
const CMD_SAVE: i32 = 2;
const CMD_OCR: i32 = 3;
const CMD_RESET_ZOOM: i32 = 4;
const CMD_OPACITY_100: i32 = 10;
const CMD_OPACITY_75: i32 = 11;
const CMD_OPACITY_50: i32 = 12;
const CMD_CLOSE: i32 = 20;
const CMD_CLOSE_ALL: i32 = 21;

struct PinRequest {
    x: i32,
    y: i32,
    width: u32,
    height: u32,
    bgra: Vec<u8>,
}

struct PinHost {
    host_hwnd: usize,
    queue: Mutex<Vec<PinRequest>>,
}

static PIN_HOST: OnceLock<PinHost> = OnceLock::new();

struct PinWindow {
    width: u32,
    height: u32,
    bgra: Vec<u8>,
    scale: f32,
    opacity: u8,
    dragging: bool,
    drag_start_cursor: POINT,
    drag_start_win: POINT,
}

thread_local! {
    static OPEN_PINS: std::cell::RefCell<HashMap<isize, Box<PinWindow>>> =
        std::cell::RefCell::new(HashMap::new());
}

/// Spawns a new always-on-top floating pin window displaying the captured BGRA image.
pub fn spawn_pin(screen_x: i32, screen_y: i32, width: u32, height: u32, bgra: Vec<u8>) {
    if width == 0 || height == 0 || bgra.len() != (width as usize) * (height as usize) * 4 {
        return;
    }
    let host = ensure_host();
    if host.host_hwnd == 0 {
        return;
    }
    host.queue.lock().unwrap().push(PinRequest {
        x: screen_x,
        y: screen_y,
        width,
        height,
        bgra,
    });
    unsafe {
        let _ = PostMessageW(
            Some(HWND(host.host_hwnd as *mut _)),
            WM_SPAWN_PIN,
            WPARAM(0),
            LPARAM(0),
        );
    }
}

/// Closes all open floating pin windows.
#[allow(dead_code)]
pub fn close_all() {
    if let Some(host) = PIN_HOST.get()
        && host.host_hwnd != 0
    {
        unsafe {
            let _ = PostMessageW(
                Some(HWND(host.host_hwnd as *mut _)),
                WM_CLOSE_ALL_PINS,
                WPARAM(0),
                LPARAM(0),
            );
        }
    }
}

fn ensure_host() -> &'static PinHost {
    PIN_HOST.get_or_init(|| {
        let (tx, rx) = std::sync::mpsc::sync_channel::<usize>(1);
        let _ = std::thread::Builder::new()
            .name("argus-pin-host".into())
            .spawn(move || pin_thread_main(tx));
        let host_hwnd = rx.recv().unwrap_or(0);
        PinHost {
            host_hwnd,
            queue: Mutex::new(Vec::new()),
        }
    })
}

fn pin_thread_main(ready: std::sync::mpsc::SyncSender<usize>) {
    unsafe {
        let hinst = GetModuleHandleW(None).unwrap_or_default();

        let host_class = WNDCLASSEXW {
            cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
            lpfnWndProc: Some(host_wnd_proc),
            hInstance: hinst.into(),
            lpszClassName: w!("ArgusPinHostClass"),
            ..Default::default()
        };
        let _ = RegisterClassExW(&host_class);

        let pin_class = WNDCLASSEXW {
            cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
            style: windows::Win32::UI::WindowsAndMessaging::CS_DBLCLKS,
            lpfnWndProc: Some(pin_wnd_proc),
            hInstance: hinst.into(),
            lpszClassName: w!("ArgusPinWindowClass"),
            ..Default::default()
        };
        let _ = RegisterClassExW(&pin_class);

        // Ensure message queue exists before creating host window.
        let mut msg = MSG::default();
        let _ = PeekMessageW(&mut msg, None, 0, 0, PM_NOREMOVE);

        let Ok(host_hwnd) = CreateWindowExW(
            Default::default(),
            w!("ArgusPinHostClass"),
            w!(""),
            Default::default(),
            0,
            0,
            0,
            0,
            Some(HWND_MESSAGE),
            None,
            Some(hinst.into()),
            None,
        ) else {
            let _ = ready.send(0);
            return;
        };

        let _ = ready.send(host_hwnd.0 as usize);

        while GetMessageW(&mut msg, None, 0, 0).as_bool() {
            let _ = TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
}

unsafe extern "system" fn host_wnd_proc(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    match msg {
        WM_SPAWN_PIN => {
            if let Some(host) = PIN_HOST.get() {
                let items: Vec<PinRequest> = std::mem::take(&mut *host.queue.lock().unwrap());
                for req in items {
                    create_pin_window(req);
                }
            }
            LRESULT(0)
        }
        WM_CLOSE_ALL_PINS => {
            let hwnds: Vec<HWND> =
                OPEN_PINS.with(|map| map.borrow().keys().map(|&k| HWND(k as *mut _)).collect());
            for h in hwnds {
                unsafe {
                    let _ = DestroyWindow(h);
                }
            }
            LRESULT(0)
        }
        _ => unsafe { DefWindowProcW(hwnd, msg, wparam, lparam) },
    }
}

fn create_pin_window(req: PinRequest) {
    let win_w = req.width as i32 + BORDER_PX * 2;
    let win_h = req.height as i32 + BORDER_PX * 2;
    let win_x = req.x - BORDER_PX;
    let win_y = req.y - BORDER_PX;

    let state = Box::new(PinWindow {
        width: req.width,
        height: req.height,
        bgra: req.bgra,
        scale: 1.0,
        opacity: 255,
        dragging: false,
        drag_start_cursor: POINT::default(),
        drag_start_win: POINT::default(),
    });

    unsafe {
        let hinst = GetModuleHandleW(None).unwrap_or_default();
        let Ok(hwnd) = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
            w!("ArgusPinWindowClass"),
            w!("Argus Pin"),
            WS_POPUP,
            win_x,
            win_y,
            win_w,
            win_h,
            None,
            None,
            Some(hinst.into()),
            None,
        ) else {
            return;
        };

        let ptr = &*state as *const PinWindow as isize;
        let _ = SetWindowLongPtrW(hwnd, GWLP_USERDATA, ptr);
        OPEN_PINS.with(|map| {
            map.borrow_mut().insert(hwnd.0 as isize, state);
        });

        let _ = SetLayeredWindowAttributes(hwnd, COLORREF(0), 255, LWA_ALPHA);
        let _ = SetWindowPos(
            hwnd,
            Some(HWND_TOPMOST),
            win_x,
            win_y,
            win_w,
            win_h,
            SWP_NOACTIVATE,
        );
        let _ = ShowWindow(hwnd, SW_SHOW);
        let _ = InvalidateRect(Some(hwnd), None, false);
    }
}

fn with_pin_mut<R>(hwnd: HWND, f: impl FnOnce(&mut PinWindow) -> R) -> Option<R> {
    OPEN_PINS.with(|map| {
        let mut guard = map.borrow_mut();
        guard.get_mut(&(hwnd.0 as isize)).map(|pin| f(pin))
    })
}

fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

unsafe extern "system" fn pin_wnd_proc(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        pin_wnd_proc_inner(hwnd, msg, wparam, lparam)
    })) {
        Ok(res) => res,
        Err(payload) => {
            log::error!("screenshot pin wnd_proc panicked: {payload:?}");
            unsafe {
                let _ = ReleaseCapture();
            }
            LRESULT(0)
        }
    }
}

fn pin_wnd_proc_inner(hwnd: HWND, msg: u32, wparam: WPARAM, lparam: LPARAM) -> LRESULT {
    match msg {
        WM_ERASEBKGND => LRESULT(1),
        WM_SETCURSOR => {
            if let Ok(cur) = unsafe { LoadCursorW(None, IDC_SIZEALL) } {
                unsafe {
                    SetCursor(Some(cur));
                }
            }
            LRESULT(1)
        }
        WM_PAINT => {
            let mut ps = PAINTSTRUCT::default();
            let hdc = unsafe { BeginPaint(hwnd, &mut ps) };
            let mut rc = RECT::default();
            let _ = unsafe { windows::Win32::UI::WindowsAndMessaging::GetClientRect(hwnd, &mut rc) };
            let cw = (rc.right - rc.left).max(1);
            let ch = (rc.bottom - rc.top).max(1);

            // Outer crisp cyan-blue accent border (2px).
            let border_brush = unsafe { CreateSolidBrush(COLORREF(0x00F8_BD38)) }; // RGB(56, 189, 248) in BGR
            let _ = unsafe { FillRect(hdc, &rc, border_brush) };
            let _ = unsafe { DeleteObject(border_brush.into()) };

            OPEN_PINS.with(|map| {
                if let Some(pin) = map.borrow().get(&(hwnd.0 as isize)) {
                    let bmi = BITMAPINFO {
                        bmiHeader: BITMAPINFOHEADER {
                            biSize: std::mem::size_of::<BITMAPINFOHEADER>() as u32,
                            biWidth: pin.width as i32,
                            biHeight: -(pin.height as i32), // top-down
                            biPlanes: 1,
                            biBitCount: 32,
                            biCompression: BI_RGB.0,
                            ..Default::default()
                        },
                        ..Default::default()
                    };
                    unsafe {
                        let _ = SetStretchBltMode(hdc, HALFTONE);
                        let _ = SetBrushOrgEx(hdc, 0, 0, None);
                        let _ = StretchDIBits(
                            hdc,
                            BORDER_PX,
                            BORDER_PX,
                            (cw - BORDER_PX * 2).max(1),
                            (ch - BORDER_PX * 2).max(1),
                            0,
                            0,
                            pin.width as i32,
                            pin.height as i32,
                            Some(pin.bgra.as_ptr().cast()),
                            &bmi,
                            DIB_RGB_COLORS,
                            SRCCOPY,
                        );
                    }
                }
            });

            let _ = unsafe { EndPaint(hwnd, &ps) };
            LRESULT(0)
        }
        WM_LBUTTONDOWN => {
            let mut cursor = POINT::default();
            let mut wr = RECT::default();
            unsafe {
                let _ = GetCursorPos(&mut cursor);
                let _ = GetWindowRect(hwnd, &mut wr);
                let _ = SetForegroundWindow(hwnd);
                SetCapture(hwnd);
            }
            with_pin_mut(hwnd, |pin| {
                pin.dragging = true;
                pin.drag_start_cursor = cursor;
                pin.drag_start_win = POINT {
                    x: wr.left,
                    y: wr.top,
                };
            });
            LRESULT(0)
        }
        WM_MOUSEMOVE => {
            let move_to = with_pin_mut(hwnd, |pin| {
                if !pin.dragging {
                    return None;
                }
                let mut cursor = POINT::default();
                let _ = unsafe { GetCursorPos(&mut cursor) };
                Some((
                    pin.drag_start_win.x + (cursor.x - pin.drag_start_cursor.x),
                    pin.drag_start_win.y + (cursor.y - pin.drag_start_cursor.y),
                ))
            })
            .flatten();
            if let Some((nx, ny)) = move_to {
                unsafe {
                    let _ = SetWindowPos(
                        hwnd,
                        Some(HWND_TOPMOST),
                        nx,
                        ny,
                        0,
                        0,
                        SWP_NOSIZE | SWP_NOACTIVATE,
                    );
                }
            }
            LRESULT(0)
        }
        WM_LBUTTONUP => {
            with_pin_mut(hwnd, |pin| {
                pin.dragging = false;
            });
            unsafe {
                let _ = ReleaseCapture();
            }
            LRESULT(0)
        }
        WM_LBUTTONDBLCLK | WM_MBUTTONDOWN => {
            unsafe {
                let _ = DestroyWindow(hwnd);
            }
            LRESULT(0)
        }
        WM_MOUSEWHEEL => {
            let delta = ((wparam.0 >> 16) as u16) as i16;
            let ctrl = unsafe { GetAsyncKeyState(i32::from(VK_CONTROL.0)) < 0 };
            if ctrl {
                let new_alpha = with_pin_mut(hwnd, |pin| {
                    let step = if delta > 0 { 22i32 } else { -22i32 };
                    pin.opacity = (i32::from(pin.opacity) + step).clamp(55, 255) as u8;
                    pin.opacity
                });
                if let Some(a) = new_alpha {
                    unsafe {
                        let _ = SetLayeredWindowAttributes(hwnd, COLORREF(0), a, LWA_ALPHA);
                    }
                }
            } else {
                let resize = with_pin_mut(hwnd, |pin| {
                    let factor = if delta > 0 { 1.1 } else { 1.0 / 1.1 };
                    pin.scale = (pin.scale * factor).clamp(0.25, 4.0);
                    let nw = ((pin.width as f32 * pin.scale).round() as i32).max(32) + BORDER_PX * 2;
                    let nh = ((pin.height as f32 * pin.scale).round() as i32).max(32) + BORDER_PX * 2;
                    (nw, nh)
                });
                if let Some((nw, nh)) = resize {
                    let mut wr = RECT::default();
                    let _ = unsafe { GetWindowRect(hwnd, &mut wr) };
                    let old_w = (wr.right - wr.left).max(1);
                    let old_h = (wr.bottom - wr.top).max(1);
                    let nx = wr.left - (nw - old_w) / 2;
                    let ny = wr.top - (nh - old_h) / 2;
                    unsafe {
                        let _ = SetWindowPos(
                            hwnd,
                            Some(HWND_TOPMOST),
                            nx,
                            ny,
                            nw,
                            nh,
                            SWP_NOACTIVATE,
                        );
                        let _ = InvalidateRect(Some(hwnd), None, false);
                    }
                }
            }
            LRESULT(0)
        }
        WM_KEYDOWN => {
            let vk = wparam.0 as u16;
            let ctrl = unsafe { GetAsyncKeyState(i32::from(VK_CONTROL.0)) < 0 };
            if vk == VK_ESCAPE.0 {
                unsafe {
                    let _ = DestroyWindow(hwnd);
                }
            } else if ctrl && vk == b'C' as u16 {
                pin_copy(hwnd);
            } else if ctrl && vk == b'S' as u16 {
                pin_save(hwnd);
            } else if vk == b'O' as u16 {
                pin_ocr(hwnd);
            }
            LRESULT(0)
        }
        WM_RBUTTONUP => {
            show_pin_menu(hwnd);
            LRESULT(0)
        }
        WM_DESTROY => {
            let _ = unsafe { GetWindowLongPtrW(hwnd, GWLP_USERDATA) };
            OPEN_PINS.with(|map| {
                map.borrow_mut().remove(&(hwnd.0 as isize));
            });
            LRESULT(0)
        }
        _ => unsafe { DefWindowProcW(hwnd, msg, wparam, lparam) },
    }
}

fn pin_copy(hwnd: HWND) {
    let data = OPEN_PINS.with(|map| {
        map.borrow()
            .get(&(hwnd.0 as isize))
            .map(|p| (p.width, p.height, p.bgra.clone()))
    });
    if let Some((w, h, bgra)) = data {
        match clipboard::copy_bgra_image(w, h, &bgra) {
            Ok(()) => show_pill_notice(&tr!("screenshot.toast.copied")),
            Err(e) => show_pill_notice(&e),
        }
    }
}

fn pin_save(hwnd: HWND) {
    let data = OPEN_PINS.with(|map| {
        map.borrow()
            .get(&(hwnd.0 as isize))
            .map(|p| (p.width, p.height, p.bgra.clone()))
    });
    if let Some((w, h, bgra)) = data {
        std::thread::spawn(move || {
            if let Ok(Some(path)) = clipboard::save_png_dialog(w, h, &bgra) {
                let name = path
                    .file_name()
                    .and_then(|n| n.to_str())
                    .unwrap_or("screenshot.png");
                show_pill_notice(&tr!("screenshot.toast.saved", name = name));
            }
        });
    }
}

fn pin_ocr(hwnd: HWND) {
    let data = OPEN_PINS.with(|map| {
        map.borrow()
            .get(&(hwnd.0 as isize))
            .map(|p| (p.width, p.height, p.bgra.clone()))
    });
    if let Some((w, h, bgra)) = data {
        std::thread::spawn(move || match ocr::recognize_bgra(w, h, &bgra) {
            Ok(text) if !text.is_empty() => {
                let chars = text.chars().count();
                let _ = clipboard::copy_text(&text);
                show_pill_notice(&tr!("screenshot.toast.ocrCopied", count = chars));
            }
            Ok(_) => show_pill_notice(&tr!("screenshot.toast.ocrEmpty")),
            Err(_) => show_pill_notice(&tr!("screenshot.toast.ocrFailed")),
        });
    }
}

fn show_pin_menu(hwnd: HWND) {
    let opacity = OPEN_PINS
        .with(|map| map.borrow().get(&(hwnd.0 as isize)).map(|p| p.opacity))
        .unwrap_or(255);

    unsafe {
        let Ok(menu) = CreatePopupMenu() else { return };
        let items: [(i32, String, bool); 9] = [
            (CMD_COPY, tr!("screenshot.pin.copy"), false),
            (CMD_SAVE, tr!("screenshot.pin.save"), false),
            (CMD_OCR, tr!("screenshot.pin.ocr"), false),
            (CMD_RESET_ZOOM, tr!("screenshot.pin.resetZoom"), false),
            (CMD_OPACITY_100, tr!("screenshot.pin.opacity100"), opacity >= 240),
            (CMD_OPACITY_75, tr!("screenshot.pin.opacity75"), (160..240).contains(&opacity)),
            (CMD_OPACITY_50, tr!("screenshot.pin.opacity50"), opacity < 160),
            (CMD_CLOSE, tr!("screenshot.pin.close"), false),
            (CMD_CLOSE_ALL, tr!("screenshot.pin.closeAll"), false),
        ];

        for (idx, (id, label, checked)) in items.iter().enumerate() {
            if idx == 4 || idx == 7 {
                let _ = AppendMenuW(menu, MF_SEPARATOR, 0, PCWSTR::null());
            }
            let wtext = wide(label);
            let flags = if *checked {
                MF_STRING | MF_CHECKED
            } else {
                MF_STRING
            };
            let _ = AppendMenuW(menu, flags, *id as usize, PCWSTR(wtext.as_ptr()));
        }

        let mut pt = POINT::default();
        let _ = GetCursorPos(&mut pt);
        let _ = SetForegroundWindow(hwnd);
        let selected = TrackPopupMenu(
            menu,
            TPM_RETURNCMD | TPM_RIGHTBUTTON,
            pt.x,
            pt.y,
            None,
            hwnd,
            None,
        )
        .0;
        let _ = DestroyMenu(menu);

        match selected {
            CMD_COPY => pin_copy(hwnd),
            CMD_SAVE => pin_save(hwnd),
            CMD_OCR => pin_ocr(hwnd),
            CMD_RESET_ZOOM => {
                if let Some((nw, nh)) = with_pin_mut(hwnd, |pin| {
                    pin.scale = 1.0;
                    (pin.width as i32 + BORDER_PX * 2, pin.height as i32 + BORDER_PX * 2)
                }) {
                    let _ = SetWindowPos(
                        hwnd,
                        Some(HWND_TOPMOST),
                        0,
                        0,
                        nw,
                        nh,
                        SWP_NOMOVE | SWP_NOACTIVATE,
                    );
                    let _ = InvalidateRect(Some(hwnd), None, false);
                }
            }
            CMD_OPACITY_100 | CMD_OPACITY_75 | CMD_OPACITY_50 => {
                let a = match selected {
                    CMD_OPACITY_75 => 192,
                    CMD_OPACITY_50 => 128,
                    _ => 255,
                };
                with_pin_mut(hwnd, |pin| pin.opacity = a);
                let _ = SetLayeredWindowAttributes(hwnd, COLORREF(0), a, LWA_ALPHA);
            }
            CMD_CLOSE => {
                let _ = DestroyWindow(hwnd);
            }
            CMD_CLOSE_ALL => close_all(),
            _ => {}
        }
    }
}
