//! Multi-monitor desktop capture and visible window geometry snapping.

use windows::Win32::Foundation::{HWND, LPARAM, RECT};
use windows::core::BOOL;
use windows::Win32::Graphics::Dwm::{
    DWMWA_CLOAKED, DWMWA_EXTENDED_FRAME_BOUNDS, DwmGetWindowAttribute,
};
use windows::Win32::Graphics::Gdi::{
    BI_RGB, BITMAPINFO, BITMAPINFOHEADER, BitBlt, CAPTUREBLT, CreateCompatibleDC,
    CreateDIBSection, DIB_RGB_COLORS, DeleteDC, DeleteObject, EnumDisplayMonitors, GetDC, HDC,
    HMONITOR, ReleaseDC, SRCCOPY, SelectObject,
};
use windows::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GWL_EXSTYLE, GetSystemMetrics, GetWindowLongPtrW, GetWindowRect, IsIconic,
    IsWindowVisible, SM_CXVIRTUALSCREEN, SM_CYVIRTUALSCREEN, SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN,
    WS_EX_TOOLWINDOW,
};

/// Integer pixel rectangle in virtual-desktop-local coordinates (`0..width`, `0..height`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct RectI {
    pub left: i32,
    pub top: i32,
    pub right: i32,
    pub bottom: i32,
}

impl RectI {
    pub const fn new(left: i32, top: i32, right: i32, bottom: i32) -> Self {
        Self {
            left,
            top,
            right,
            bottom,
        }
    }

    pub fn normalized(x0: i32, y0: i32, x1: i32, y1: i32) -> Self {
        Self {
            left: x0.min(x1),
            top: y0.min(y1),
            right: x0.max(x1),
            bottom: y0.max(y1),
        }
    }

    pub const fn width(self) -> i32 {
        if self.right > self.left {
            self.right - self.left
        } else {
            0
        }
    }

    pub const fn height(self) -> i32 {
        if self.bottom > self.top {
            self.bottom - self.top
        } else {
            0
        }
    }

    pub const fn is_empty(self) -> bool {
        self.right <= self.left || self.bottom <= self.top
    }

    pub const fn contains(self, x: i32, y: i32) -> bool {
        x >= self.left && x < self.right && y >= self.top && y < self.bottom
    }

    pub fn clamp(self, max_w: i32, max_h: i32) -> Self {
        let left = self.left.clamp(0, max_w);
        let top = self.top.clamp(0, max_h);
        let right = self.right.clamp(left, max_w);
        let bottom = self.bottom.clamp(top, max_h);
        Self {
            left,
            top,
            right,
            bottom,
        }
    }

    pub fn translate(self, dx: i32, dy: i32) -> Self {
        Self {
            left: self.left + dx,
            top: self.top + dy,
            right: self.right + dx,
            bottom: self.bottom + dy,
        }
    }
}

/// Frozen snapshot of the entire virtual desktop with Z-ordered window bounds.
pub struct CapturedDesktop {
    pub origin_x: i32,
    pub origin_y: i32,
    pub width: i32,
    pub height: i32,
    /// Top-down 32-bit BGRA pixels (`width * height * 4`), alpha always 255.
    pub bgra: Vec<u8>,
    /// Visible top-level window rects in Z-order (front-most first), local coordinates.
    pub windows: Vec<RectI>,
    /// Physical monitor rects in local coordinates.
    pub monitors: Vec<RectI>,
}

impl CapturedDesktop {
    /// Captures all monitors into a single top-down BGRA buffer and collects visible window bounds.
    pub fn capture() -> Option<Self> {
        let origin_x = unsafe { GetSystemMetrics(SM_XVIRTUALSCREEN) };
        let origin_y = unsafe { GetSystemMetrics(SM_YVIRTUALSCREEN) };
        let width = unsafe { GetSystemMetrics(SM_CXVIRTUALSCREEN) };
        let height = unsafe { GetSystemMetrics(SM_CYVIRTUALSCREEN) };
        if width <= 0 || height <= 0 {
            return None;
        }

        let windows = enumerate_windows(origin_x, origin_y, width, height);
        let monitors = enumerate_monitors(origin_x, origin_y, width, height);
        let bgra = capture_virtual_bgra(origin_x, origin_y, width, height)?;

        Some(Self {
            origin_x,
            origin_y,
            width,
            height,
            bgra,
            windows,
            monitors,
        })
    }

    /// Returns `(r, g, b)` at virtual-local `(x, y)`.
    pub fn pixel_rgb(&self, x: i32, y: i32) -> (u8, u8, u8) {
        if self.width <= 0 || self.height <= 0 {
            return (0, 0, 0);
        }
        let cx = x.clamp(0, self.width - 1) as usize;
        let cy = y.clamp(0, self.height - 1) as usize;
        let idx = (cy * self.width as usize + cx) * 4;
        (self.bgra[idx + 2], self.bgra[idx + 1], self.bgra[idx])
    }

    /// Returns the topmost visible window under `(x, y)`, falling back to the monitor under `(x, y)`.
    pub fn snap_at(&self, x: i32, y: i32) -> RectI {
        if let Some(&win) = self.windows.iter().find(|r| r.contains(x, y)) {
            return win;
        }
        self.monitor_at(x, y)
    }

    /// Returns the monitor rect containing `(x, y)`, or the entire virtual desktop.
    pub fn monitor_at(&self, x: i32, y: i32) -> RectI {
        self.monitors
            .iter()
            .copied()
            .find(|m| m.contains(x, y))
            .unwrap_or(RectI::new(0, 0, self.width, self.height))
    }

    /// Crops `rect` into a fresh tightly-packed top-down BGRA buffer.
    pub fn crop_bgra(&self, rect: RectI) -> Option<(u32, u32, Vec<u8>)> {
        let r = rect.clamp(self.width, self.height);
        if r.is_empty() {
            return None;
        }
        let w = r.width() as usize;
        let h = r.height() as usize;
        let stride = self.width as usize * 4;
        let row_bytes = w * 4;
        let mut out = vec![0u8; row_bytes * h];
        for row in 0..h {
            let src_off = (r.top as usize + row) * stride + r.left as usize * 4;
            let dst_off = row * row_bytes;
            out[dst_off..dst_off + row_bytes]
                .copy_from_slice(&self.bgra[src_off..src_off + row_bytes]);
        }
        Some((w as u32, h as u32, out))
    }
}

fn capture_virtual_bgra(origin_x: i32, origin_y: i32, width: i32, height: i32) -> Option<Vec<u8>> {
    unsafe {
        let screen_dc = GetDC(None);
        if screen_dc.is_invalid() {
            return None;
        }
        let mem_dc = CreateCompatibleDC(Some(screen_dc));
        if mem_dc.is_invalid() {
            let _ = ReleaseDC(None, screen_dc);
            return None;
        }

        let bmi = BITMAPINFO {
            bmiHeader: BITMAPINFOHEADER {
                biSize: std::mem::size_of::<BITMAPINFOHEADER>() as u32,
                biWidth: width,
                biHeight: -height, // top-down DIB
                biPlanes: 1,
                biBitCount: 32,
                biCompression: BI_RGB.0,
                ..Default::default()
            },
            ..Default::default()
        };

        let mut bits: *mut std::ffi::c_void = std::ptr::null_mut();
        let bitmap = match CreateDIBSection(Some(mem_dc), &bmi, DIB_RGB_COLORS, &mut bits, None, 0)
        {
            Ok(bmp) if !bmp.is_invalid() && !bits.is_null() => bmp,
            _ => {
                let _ = DeleteDC(mem_dc);
                let _ = ReleaseDC(None, screen_dc);
                return None;
            }
        };

        let prev = SelectObject(mem_dc, bitmap.into());
        let ok = BitBlt(
            mem_dc,
            0,
            0,
            width,
            height,
            Some(screen_dc),
            origin_x,
            origin_y,
            SRCCOPY | CAPTUREBLT,
        )
        .is_ok();

        let byte_len = (width as usize) * (height as usize) * 4;
        let out = if ok {
            let src = std::slice::from_raw_parts(bits as *const u8, byte_len);
            let mut buf = src.to_vec();
            for chunk in buf.chunks_exact_mut(4) {
                chunk[3] = 255;
            }
            Some(buf)
        } else {
            None
        };

        let _ = SelectObject(mem_dc, prev);
        let _ = DeleteObject(bitmap.into());
        let _ = DeleteDC(mem_dc);
        let _ = ReleaseDC(None, screen_dc);
        out
    }
}

struct EnumWindowsCtx {
    origin_x: i32,
    origin_y: i32,
    width: i32,
    height: i32,
    out: Vec<RectI>,
}

fn enumerate_windows(origin_x: i32, origin_y: i32, width: i32, height: i32) -> Vec<RectI> {
    let mut ctx = EnumWindowsCtx {
        origin_x,
        origin_y,
        width,
        height,
        out: Vec::with_capacity(64),
    };
    unsafe {
        let _ = EnumWindows(Some(enum_window_proc), LPARAM(&mut ctx as *mut _ as isize));
    }
    ctx.out
}

unsafe extern "system" fn enum_window_proc(hwnd: HWND, lparam: LPARAM) -> BOOL {
    let ctx = unsafe { &mut *(lparam.0 as *mut EnumWindowsCtx) };
    if unsafe { !IsWindowVisible(hwnd).as_bool() || IsIconic(hwnd).as_bool() } {
        return BOOL(1);
    }
    // Skip tiny/invisible tool windows unless they have real size.
    let ex_style = unsafe { GetWindowLongPtrW(hwnd, GWL_EXSTYLE) as u32 };
    let mut cloaked: u32 = 0;
    let _ = unsafe {
        DwmGetWindowAttribute(
            hwnd,
            DWMWA_CLOAKED,
            (&mut cloaked as *mut u32).cast(),
            std::mem::size_of::<u32>() as u32,
        )
    };
    if cloaked != 0 {
        return BOOL(1);
    }

    let mut rect = RECT::default();
    let got_dwm = unsafe {
        DwmGetWindowAttribute(
            hwnd,
            DWMWA_EXTENDED_FRAME_BOUNDS,
            (&mut rect as *mut RECT).cast(),
            std::mem::size_of::<RECT>() as u32,
        )
    }
    .is_ok();
    if !got_dwm && unsafe { GetWindowRect(hwnd, &mut rect) }.is_err() {
        return BOOL(1);
    }

    let local = RectI::new(
        rect.left - ctx.origin_x,
        rect.top - ctx.origin_y,
        rect.right - ctx.origin_x,
        rect.bottom - ctx.origin_y,
    )
    .clamp(ctx.width, ctx.height);

    // Ignore degenerate windows and fullscreen desktop shell backdrops.
    let is_tool = (ex_style & WS_EX_TOOLWINDOW.0) != 0;
    if local.width() >= 24 && local.height() >= 24 && (!is_tool || local.width() >= 80) {
        ctx.out.push(local);
    }
    BOOL(1)
}

struct EnumMonitorsCtx {
    origin_x: i32,
    origin_y: i32,
    width: i32,
    height: i32,
    out: Vec<RectI>,
}

fn enumerate_monitors(origin_x: i32, origin_y: i32, width: i32, height: i32) -> Vec<RectI> {
    let mut ctx = EnumMonitorsCtx {
        origin_x,
        origin_y,
        width,
        height,
        out: Vec::with_capacity(4),
    };
    unsafe {
        let _ = EnumDisplayMonitors(
            None,
            None,
            Some(enum_monitor_proc),
            LPARAM(&mut ctx as *mut _ as isize),
        );
    }
    ctx.out
}

unsafe extern "system" fn enum_monitor_proc(
    _monitor: HMONITOR,
    _hdc: HDC,
    rect: *mut RECT,
    lparam: LPARAM,
) -> BOOL {
    let ctx = unsafe { &mut *(lparam.0 as *mut EnumMonitorsCtx) };
    if let Some(r) = unsafe { rect.as_ref() } {
        let local = RectI::new(
            r.left - ctx.origin_x,
            r.top - ctx.origin_y,
            r.right - ctx.origin_x,
            r.bottom - ctx.origin_y,
        )
        .clamp(ctx.width, ctx.height);
        if !local.is_empty() {
            ctx.out.push(local);
        }
    }
    BOOL(1)
}

#[cfg(test)]
mod tests {
    use super::RectI;

    #[test]
    fn rect_normalize_and_clamp() {
        let r = RectI::normalized(120, 80, 20, 10);
        assert_eq!(r, RectI::new(20, 10, 120, 80));
        assert_eq!(r.width(), 100);
        assert_eq!(r.height(), 70);
        assert!(r.contains(20, 10));
        assert!(!r.contains(120, 80));
        assert_eq!(r.clamp(100, 50), RectI::new(20, 10, 100, 50));
    }
}
