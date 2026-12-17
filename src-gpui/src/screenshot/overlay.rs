//! Full-virtual-desktop interactive screenshot overlay: smart window snapping,
//! 1:1 pixel magnifier & color picker, vector/mosaic/text/step annotation,
//! native IME text editing, floating Fluent toolbar, Pin, OCR, Save, and Copy.

use std::cell::RefCell;

use argus_core::tr;
use tiny_skia::{
    Color, FillRule, LineCap, LineJoin, Paint, PathBuilder, PixmapMut, Rect, Stroke, Transform,
};
use windows::Win32::Foundation::{COLORREF, HWND, LPARAM, LRESULT, POINT, WPARAM};
use windows::Win32::Graphics::Gdi::{
    ANTIALIASED_QUALITY, BI_RGB, BITMAPINFO, BITMAPINFOHEADER, BeginPaint, BitBlt,
    CLIP_DEFAULT_PRECIS, CreateCompatibleDC, CreateDIBSection, CreateFontW, CreateSolidBrush,
    DEFAULT_CHARSET, DEFAULT_PITCH, DIB_RGB_COLORS, DeleteDC, DeleteObject, EndPaint, FW_SEMIBOLD,
    HBITMAP, HBRUSH, HDC, HFONT, InvalidateRect, OUT_TT_PRECIS, PAINTSTRUCT, SRCCOPY, SelectObject,
    SetBkColor, SetTextColor,
};
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::UI::Input::KeyboardAndMouse::{
    GetAsyncKeyState, ReleaseCapture, SetCapture, SetFocus, VK_CONTROL, VK_DOWN, VK_ESCAPE, VK_F3,
    VK_LEFT, VK_RETURN, VK_RIGHT, VK_SHIFT, VK_UP,
};
use windows::Win32::UI::WindowsAndMessaging::{
    CS_DBLCLKS, CreateWindowExW, DefWindowProcW, DestroyWindow, DispatchMessageW, ES_AUTOHSCROLL,
    ES_AUTOVSCROLL, ES_MULTILINE, GetCursorPos, GetMessageW, GetWindowTextLengthW, GetWindowTextW,
    HWND_TOPMOST, IDC_ARROW, IDC_CROSS, IDC_HAND, IDC_IBEAM, IDC_SIZEALL, IDC_SIZENESW, IDC_SIZENS,
    IDC_SIZENWSE, IDC_SIZEWE, LoadCursorW, MSG, PostQuitMessage, RegisterClassExW, SW_SHOW,
    SWP_SHOWWINDOW, SendMessageW, SetCursor, SetCursorPos, SetForegroundWindow, SetWindowPos,
    ShowWindow, TranslateMessage, WINDOW_STYLE, WM_CTLCOLOREDIT, WM_DESTROY, WM_ERASEBKGND,
    WM_KEYDOWN, WM_LBUTTONDBLCLK, WM_LBUTTONDOWN, WM_LBUTTONUP, WM_MOUSEMOVE, WM_PAINT,
    WM_RBUTTONUP, WM_SETCURSOR, WM_SETFONT, WNDCLASSEXW, WS_BORDER, WS_CHILD, WS_EX_TOOLWINDOW,
    WS_EX_TOPMOST, WS_POPUP, WS_VISIBLE,
};
use windows::core::w;

use super::annotate::{
    Annotation, MosaicStyle, PALETTE, Rgb, StrokeSize, ToolKind, draw_gdi_text, render_annotations,
    snap_45, snap_square,
};
use super::capture::{CapturedDesktop, RectI};
use super::{clipboard, ocr, pin, show_pill_notice};

const HANDLE_HALF: i32 = 4;
const BTN_SIZE: i32 = 34;
const BTN_GAP: i32 = 3;
const BAR_PAD_X: i32 = 8;
const BAR_PAD_Y: i32 = 6;
const BAR_HEIGHT: i32 = BTN_SIZE + BAR_PAD_Y * 2;
const SUBBAR_HEIGHT: i32 = 36;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Phase {
    Hover,
    DraggingSelection { start_x: i32, start_y: i32 },
    Editing,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ResizeHandle {
    Move,
    NW,
    N,
    NE,
    E,
    SE,
    S,
    SW,
    W,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ToolbarAction {
    Tool(ToolKind),
    Undo,
    Redo,
    Pin,
    Ocr,
    Save,
    Cancel,
    Copy,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum SubAction {
    Size(StrokeSize),
    Color(usize),
    MosaicMode(MosaicStyle),
}

#[derive(Debug, Clone, Copy)]
struct ToolbarButton {
    rect: RectI,
    action: ToolbarAction,
}

#[derive(Debug, Clone, Copy)]
struct SubButton {
    rect: RectI,
    action: SubAction,
}

struct ActiveTextEdit {
    hwnd: HWND,
    font: HFONT,
    bg_brush: HBRUSH,
    x: i32,
    y: i32,
    color: Rgb,
    font_px: i32,
}

impl ActiveTextEdit {
    fn text(&self) -> String {
        unsafe {
            let len = GetWindowTextLengthW(self.hwnd);
            if len <= 0 {
                return String::new();
            }
            let mut buf = vec![0u16; (len + 1) as usize];
            let got = GetWindowTextW(self.hwnd, &mut buf);
            String::from_utf16_lossy(&buf[..got as usize])
                .replace("\r\n", "\n")
                .trim_end()
                .to_string()
        }
    }

    fn destroy(self) {
        unsafe {
            let _ = DestroyWindow(self.hwnd);
            let _ = DeleteObject(self.font.into());
            let _ = DeleteObject(self.bg_brush.into());
        }
    }
}

struct DibBuffer {
    dc: HDC,
    bitmap: HBITMAP,
    bits: *mut u8,
    width: i32,
    height: i32,
}

impl DibBuffer {
    fn new(width: i32, height: i32) -> Option<Self> {
        unsafe {
            let dc = CreateCompatibleDC(None);
            if dc.is_invalid() {
                return None;
            }
            let bmi = BITMAPINFO {
                bmiHeader: BITMAPINFOHEADER {
                    biSize: std::mem::size_of::<BITMAPINFOHEADER>() as u32,
                    biWidth: width,
                    biHeight: -height,
                    biPlanes: 1,
                    biBitCount: 32,
                    biCompression: BI_RGB.0,
                    ..Default::default()
                },
                ..Default::default()
            };
            let mut bits: *mut std::ffi::c_void = std::ptr::null_mut();
            let Ok(bitmap) = CreateDIBSection(Some(dc), &bmi, DIB_RGB_COLORS, &mut bits, None, 0)
            else {
                let _ = DeleteDC(dc);
                return None;
            };
            if bitmap.is_invalid() || bits.is_null() {
                let _ = DeleteDC(dc);
                return None;
            }
            let _ = SelectObject(dc, bitmap.into());
            Some(Self {
                dc,
                bitmap,
                bits: bits.cast::<u8>(),
                width,
                height,
            })
        }
    }

    fn as_mut_slice(&mut self) -> &mut [u8] {
        unsafe {
            std::slice::from_raw_parts_mut(
                self.bits,
                (self.width as usize) * (self.height as usize) * 4,
            )
        }
    }
}

impl Drop for DibBuffer {
    fn drop(&mut self) {
        unsafe {
            let _ = DeleteObject(self.bitmap.into());
            let _ = DeleteDC(self.dc);
        }
    }
}

struct OverlayState {
    hwnd: HWND,
    desktop: CapturedDesktop,
    dimmed: Vec<u8>,
    dib: DibBuffer,
    phase: Phase,
    cursor_x: i32,
    cursor_y: i32,
    snapped: RectI,
    selection: RectI,
    resizing: Option<(ResizeHandle, i32, i32, RectI)>,
    tool: ToolKind,
    color_idx: usize,
    stroke_size: StrokeSize,
    mosaic_style: MosaicStyle,
    next_step: u32,
    annotations: Vec<Annotation>,
    redo_stack: Vec<Annotation>,
    drawing: Option<Annotation>,
    draw_origin: (f32, f32),
    text_edit: Option<ActiveTextEdit>,
    toolbar_rect: RectI,
    toolbar_buttons: Vec<ToolbarButton>,
    subbar_rect: RectI,
    subbar_buttons: Vec<SubButton>,
    hovered_action: Option<ToolbarAction>,
}

thread_local! {
    static ACTIVE_OVERLAY: RefCell<Option<OverlayState>> = const { RefCell::new(None) };
}

/// Runs a blocking interactive screenshot overlay session on the calling thread.
pub fn run_overlay_session() {
    let Some(desktop) = CapturedDesktop::capture() else {
        return;
    };
    let Some(dib) = DibBuffer::new(desktop.width, desktop.height) else {
        return;
    };

    // Precompute dimmed desktop copy once (<5ms) so every repaint is just memcpy!
    let mut dimmed = desktop.bgra.clone();
    for px in dimmed.chunks_exact_mut(4) {
        px[0] = ((u16::from(px[0]) * 125) >> 8) as u8;
        px[1] = ((u16::from(px[1]) * 125) >> 8) as u8;
        px[2] = ((u16::from(px[2]) * 125) >> 8) as u8;
        px[3] = 255;
    }

    let mut cur = POINT::default();
    let _ = unsafe { GetCursorPos(&mut cur) };
    let cursor_x = (cur.x - desktop.origin_x).clamp(0, desktop.width - 1);
    let cursor_y = (cur.y - desktop.origin_y).clamp(0, desktop.height - 1);
    let snapped = desktop.snap_at(cursor_x, cursor_y);

    unsafe {
        let hinst = GetModuleHandleW(None).unwrap_or_default();
        let wc = WNDCLASSEXW {
            cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
            style: CS_DBLCLKS,
            lpfnWndProc: Some(overlay_wnd_proc),
            hInstance: hinst.into(),
            lpszClassName: w!("ArgusScreenshotOverlayClass"),
            ..Default::default()
        };
        let _ = RegisterClassExW(&wc);

        let Ok(hwnd) = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
            w!("ArgusScreenshotOverlayClass"),
            w!("Argus Capture"),
            WS_POPUP,
            desktop.origin_x,
            desktop.origin_y,
            desktop.width,
            desktop.height,
            None,
            None,
            Some(hinst.into()),
            None,
        ) else {
            return;
        };

        let origin_x = desktop.origin_x;
        let origin_y = desktop.origin_y;
        let width = desktop.width;
        let height = desktop.height;

        let state = OverlayState {
            hwnd,
            desktop,
            dimmed,
            dib,
            phase: Phase::Hover,
            cursor_x,
            cursor_y,
            snapped,
            selection: RectI::default(),
            resizing: None,
            tool: ToolKind::Select,
            color_idx: 0,
            stroke_size: StrokeSize::Medium,
            mosaic_style: MosaicStyle::Pixelate,
            next_step: 1,
            annotations: Vec::new(),
            redo_stack: Vec::new(),
            drawing: None,
            draw_origin: (0.0, 0.0),
            text_edit: None,
            toolbar_rect: RectI::default(),
            toolbar_buttons: Vec::new(),
            subbar_rect: RectI::default(),
            subbar_buttons: Vec::new(),
            hovered_action: None,
        };

        ACTIVE_OVERLAY.with(|slot| *slot.borrow_mut() = Some(state));

        let _ = SetWindowPos(
            hwnd,
            Some(HWND_TOPMOST),
            origin_x,
            origin_y,
            width,
            height,
            SWP_SHOWWINDOW,
        );
        let _ = ShowWindow(hwnd, SW_SHOW);
        let _ = SetForegroundWindow(hwnd);
        let _ = SetFocus(Some(hwnd));
        let _ = InvalidateRect(Some(hwnd), None, false);

        let mut msg = MSG::default();
        while GetMessageW(&mut msg, None, 0, 0).as_bool() {
            // Intercept Ctrl+Enter / Esc when the child text Edit control has focus.
            if msg.message == WM_KEYDOWN {
                let vk = msg.wParam.0 as u16;
                let ctrl = GetAsyncKeyState(i32::from(VK_CONTROL.0)) < 0;
                let handled = ACTIVE_OVERLAY.with(|slot| {
                    let Ok(mut borrow) = slot.try_borrow_mut() else {
                        return false;
                    };
                    let Some(st) = borrow.as_mut() else {
                        return false;
                    };
                    if let Some(ref edit) = st.text_edit
                        && msg.hwnd == edit.hwnd
                    {
                        if vk == VK_ESCAPE.0 {
                            st.cancel_text_edit();
                            st.repaint();
                            return true;
                        }
                        if ctrl && vk == VK_RETURN.0 {
                            st.commit_text_edit();
                            st.repaint();
                            return true;
                        }
                    }
                    false
                });
                if handled {
                    continue;
                }
            }
            let _ = TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        ACTIVE_OVERLAY.with(|slot| {
            if let Some(mut st) = slot.borrow_mut().take() {
                st.cancel_text_edit();
            }
        });
    }
}

impl OverlayState {
    fn repaint(&self) {
        unsafe {
            let _ = InvalidateRect(Some(self.hwnd), None, false);
        }
    }

    fn current_color(&self) -> Rgb {
        PALETTE[self.color_idx.min(PALETTE.len() - 1)]
    }

    fn close(&mut self) {
        self.cancel_text_edit();
        unsafe {
            let _ = ReleaseCapture();
            let _ = DestroyWindow(self.hwnd);
        }
    }

    fn commit_text_edit(&mut self) {
        if let Some(edit) = self.text_edit.take() {
            let text = edit.text();
            let x = edit.x as f32;
            let y = edit.y as f32;
            let color = edit.color;
            let font_px = edit.font_px;
            edit.destroy();
            unsafe {
                let _ = SetFocus(Some(self.hwnd));
            }
            if !text.is_empty() {
                self.annotations.push(Annotation::Text {
                    x,
                    y,
                    text,
                    color,
                    font_px,
                });
                self.redo_stack.clear();
            }
        }
    }

    fn cancel_text_edit(&mut self) {
        if let Some(edit) = self.text_edit.take() {
            edit.destroy();
            unsafe {
                let _ = SetFocus(Some(self.hwnd));
            }
        }
    }

    fn start_text_edit(&mut self, x: i32, y: i32) {
        self.commit_text_edit();
        let font_px = self.stroke_size.font_px();
        let color = self.current_color();
        let box_w = (self.selection.right - x).clamp(160, 420);
        let box_h = (font_px * 3 + 16).clamp(48, (self.selection.bottom - y).max(48));

        unsafe {
            let hinst = GetModuleHandleW(None).unwrap_or_default();
            let style = WINDOW_STYLE(
                WS_CHILD.0
                    | WS_VISIBLE.0
                    | WS_BORDER.0
                    | (ES_MULTILINE as u32)
                    | (ES_AUTOVSCROLL as u32)
                    | (ES_AUTOHSCROLL as u32),
            );
            let Ok(edit_hwnd) = CreateWindowExW(
                Default::default(),
                w!("EDIT"),
                w!(""),
                style,
                x,
                y,
                box_w,
                box_h,
                Some(self.hwnd),
                None,
                Some(hinst.into()),
                None,
            ) else {
                return;
            };
            let face: Vec<u16> = "Microsoft YaHei UI\0".encode_utf16().collect();
            let font = CreateFontW(
                -font_px,
                0,
                0,
                0,
                FW_SEMIBOLD.0 as i32,
                0,
                0,
                0,
                DEFAULT_CHARSET,
                OUT_TT_PRECIS,
                CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY,
                DEFAULT_PITCH.0 as u32,
                windows::core::PCWSTR(face.as_ptr()),
            );
            let _ = SendMessageW(edit_hwnd, WM_SETFONT, Some(WPARAM(font.0 as usize)), Some(LPARAM(1)));
            let _ = SetFocus(Some(edit_hwnd));
            let bg_brush = CreateSolidBrush(COLORREF(0x0022_1C19)); // dark slate background
            self.text_edit = Some(ActiveTextEdit {
                hwnd: edit_hwnd,
                font,
                bg_brush,
                x,
                y,
                color,
                font_px,
            });
        }
    }

    fn rebuild_toolbar_layout(&mut self) {
        self.toolbar_buttons.clear();
        self.subbar_buttons.clear();
        self.toolbar_rect = RectI::default();
        self.subbar_rect = RectI::default();
        if self.phase != Phase::Editing || self.selection.is_empty() {
            return;
        }

        let actions = [
            ToolbarAction::Tool(ToolKind::Rect),
            ToolbarAction::Tool(ToolKind::Ellipse),
            ToolbarAction::Tool(ToolKind::Line),
            ToolbarAction::Tool(ToolKind::Arrow),
            ToolbarAction::Tool(ToolKind::Pen),
            ToolbarAction::Tool(ToolKind::Highlighter),
            ToolbarAction::Tool(ToolKind::Mosaic),
            ToolbarAction::Tool(ToolKind::Text),
            ToolbarAction::Tool(ToolKind::Step),
            ToolbarAction::Undo,
            ToolbarAction::Redo,
            ToolbarAction::Pin,
            ToolbarAction::Ocr,
            ToolbarAction::Save,
            ToolbarAction::Cancel,
            ToolbarAction::Copy,
        ];

        // Separators after index 8 (tools) and index 10 (undo/redo)
        let sep_w = 10;
        let bar_w = BAR_PAD_X * 2
            + (actions.len() as i32) * BTN_SIZE
            + ((actions.len() as i32) - 1) * BTN_GAP
            + sep_w * 2;
        let has_sub = self.tool.is_drawing();
        let total_h = if has_sub {
            BAR_HEIGHT + 6 + SUBBAR_HEIGHT
        } else {
            BAR_HEIGHT
        };

        let mon = self.desktop.monitor_at(
            (self.selection.left + self.selection.right) / 2,
            (self.selection.top + self.selection.bottom) / 2,
        );

        let mut bar_x = self.selection.right - bar_w;
        bar_x = bar_x.clamp(mon.left + 8, (mon.right - bar_w - 8).max(mon.left + 8));

        // Prefer below selection, else above selection, else inside bottom of selection.
        let mut bar_y = self.selection.bottom + 8;
        let mut sub_below = true;
        if bar_y + total_h > mon.bottom - 8 {
            if self.selection.top - 8 - total_h >= mon.top + 8 {
                bar_y = self.selection.top - 8 - BAR_HEIGHT;
                sub_below = false;
            } else {
                bar_y = (self.selection.bottom - total_h - 8).max(mon.top + 8);
                sub_below = true;
            }
        }

        self.toolbar_rect = RectI::new(bar_x, bar_y, bar_x + bar_w, bar_y + BAR_HEIGHT);

        let mut x = bar_x + BAR_PAD_X;
        let y = bar_y + BAR_PAD_Y;
        for (idx, &action) in actions.iter().enumerate() {
            if idx == 9 || idx == 11 {
                x += sep_w;
            }
            self.toolbar_buttons.push(ToolbarButton {
                rect: RectI::new(x, y, x + BTN_SIZE, y + BTN_SIZE),
                action,
            });
            x += BTN_SIZE + BTN_GAP;
        }

        if has_sub {
            let is_mosaic = self.tool == ToolKind::Mosaic;
            let sub_w = if is_mosaic { 236 } else { 324 };
            let sub_x = bar_x.clamp(mon.left + 8, (mon.right - sub_w - 8).max(mon.left + 8));
            let sub_y = if sub_below {
                self.toolbar_rect.bottom + 6
            } else {
                self.toolbar_rect.top - 6 - SUBBAR_HEIGHT
            };
            self.subbar_rect = RectI::new(sub_x, sub_y, sub_x + sub_w, sub_y + SUBBAR_HEIGHT);

            let mut sx = sub_x + 10;
            let sy = sub_y + 4;
            for size in [StrokeSize::Small, StrokeSize::Medium, StrokeSize::Large] {
                self.subbar_buttons.push(SubButton {
                    rect: RectI::new(sx, sy, sx + 26, sy + 28),
                    action: SubAction::Size(size),
                });
                sx += 28;
            }
            sx += 12; // divider gap
            if is_mosaic {
                for mode in [MosaicStyle::Pixelate, MosaicStyle::Blur] {
                    self.subbar_buttons.push(SubButton {
                        rect: RectI::new(sx, sy, sx + 60, sy + 28),
                        action: SubAction::MosaicMode(mode),
                    });
                    sx += 66;
                }
            } else {
                for idx in 0..PALETTE.len() {
                    self.subbar_buttons.push(SubButton {
                        rect: RectI::new(sx, sy + 2, sx + 24, sy + 26),
                        action: SubAction::Color(idx),
                    });
                    sx += 27;
                }
            }
        }
    }

    fn hit_resize_handle(&self, x: i32, y: i32) -> Option<ResizeHandle> {
        if self.phase != Phase::Editing || self.selection.is_empty() {
            return None;
        }
        let r = self.selection;
        let mx = (r.left + r.right) / 2;
        let my = (r.top + r.bottom) / 2;
        let pad = HANDLE_HALF + 4;
        let near = |px: i32, py: i32| (x - px).abs() <= pad && (y - py).abs() <= pad;

        if near(r.left, r.top) {
            return Some(ResizeHandle::NW);
        }
        if near(r.right, r.top) {
            return Some(ResizeHandle::NE);
        }
        if near(r.right, r.bottom) {
            return Some(ResizeHandle::SE);
        }
        if near(r.left, r.bottom) {
            return Some(ResizeHandle::SW);
        }
        if near(mx, r.top) {
            return Some(ResizeHandle::N);
        }
        if near(r.right, my) {
            return Some(ResizeHandle::E);
        }
        if near(mx, r.bottom) {
            return Some(ResizeHandle::S);
        }
        if near(r.left, my) {
            return Some(ResizeHandle::W);
        }
        if self.tool == ToolKind::Select && r.contains(x, y) {
            return Some(ResizeHandle::Move);
        }
        None
    }

    fn export_selection(&mut self, include_annotations: bool) -> Option<(u32, u32, Vec<u8>)> {
        self.commit_text_edit();
        let sel = self.selection.clamp(self.desktop.width, self.desktop.height);
        let (w, h, mut bgra) = self.desktop.crop_bgra(sel)?;
        if include_annotations && !self.annotations.is_empty() {
            render_annotations(
                &mut bgra,
                w as i32,
                h as i32,
                sel.left as f32,
                sel.top as f32,
                &self.annotations,
                None,
            );
        }
        Some((w, h, bgra))
    }

    fn action_copy(&mut self) {
        if let Some((w, h, bgra)) = self.export_selection(true) {
            self.close();
            match clipboard::copy_bgra_image(w, h, &bgra) {
                Ok(()) => show_pill_notice(&tr!("screenshot.toast.copied")),
                Err(e) => show_pill_notice(&e),
            }
        }
    }

    fn action_pin(&mut self) {
        let screen_x = self.desktop.origin_x + self.selection.left;
        let screen_y = self.desktop.origin_y + self.selection.top;
        if let Some((w, h, bgra)) = self.export_selection(true) {
            self.close();
            pin::spawn_pin(screen_x, screen_y, w, h, bgra);
            show_pill_notice(&tr!("screenshot.toast.pinned"));
        }
    }

    fn action_save(&mut self) {
        if let Some((w, h, bgra)) = self.export_selection(true) {
            self.close();
            std::thread::spawn(move || {
                match clipboard::save_png_dialog(w, h, &bgra) {
                    Ok(Some(path)) => {
                        let name = path
                            .file_name()
                            .and_then(|n| n.to_str())
                            .unwrap_or("screenshot.png");
                        show_pill_notice(&tr!("screenshot.toast.saved", name = name));
                    }
                    Ok(None) => {}
                    Err(e) => show_pill_notice(&e),
                }
            });
        }
    }

    fn action_ocr(&mut self) {
        // OCR runs on clean pixels (without opaque user annotations obscuring text).
        if let Some((w, h, bgra)) = self.export_selection(false) {
            self.close();
            std::thread::spawn(move || match ocr::recognize_bgra(w, h, &bgra) {
                Ok(text) if !text.is_empty() => {
                    let count = text.chars().count();
                    let _ = clipboard::copy_text(&text);
                    show_pill_notice(&tr!("screenshot.toast.ocrCopied", count = count));
                }
                Ok(_) => show_pill_notice(&tr!("screenshot.toast.ocrEmpty")),
                Err(_) => show_pill_notice(&tr!("screenshot.toast.ocrFailed")),
            });
        }
    }

    fn undo(&mut self) {
        self.cancel_text_edit();
        if let Some(last) = self.annotations.pop() {
            if matches!(last, Annotation::Step { .. }) {
                self.next_step = self.next_step.saturating_sub(1).max(1);
            }
            self.redo_stack.push(last);
            self.repaint();
        }
    }

    fn redo(&mut self) {
        self.cancel_text_edit();
        if let Some(item) = self.redo_stack.pop() {
            if let Annotation::Step { number, .. } = item {
                self.next_step = self.next_step.max(number + 1);
            }
            self.annotations.push(item);
            self.repaint();
        }
    }

    fn execute_toolbar_action(&mut self, action: ToolbarAction) {
        match action {
            ToolbarAction::Tool(t) => {
                self.commit_text_edit();
                self.tool = if self.tool == t { ToolKind::Select } else { t };
                self.rebuild_toolbar_layout();
                self.repaint();
            }
            ToolbarAction::Undo => self.undo(),
            ToolbarAction::Redo => self.redo(),
            ToolbarAction::Pin => self.action_pin(),
            ToolbarAction::Ocr => self.action_ocr(),
            ToolbarAction::Save => self.action_save(),
            ToolbarAction::Cancel => self.close(),
            ToolbarAction::Copy => self.action_copy(),
        }
    }

    fn execute_sub_action(&mut self, action: SubAction) {
        match action {
            SubAction::Size(s) => self.stroke_size = s,
            SubAction::Color(idx) => self.color_idx = idx.min(PALETTE.len() - 1),
            SubAction::MosaicMode(m) => self.mosaic_style = m,
        }
        self.repaint();
    }

    fn render_frame(&mut self) {
        let w = self.desktop.width;
        let h = self.desktop.height;
        let stride = w as usize * 4;

        let active_rect = match self.phase {
            Phase::Hover => self.snapped,
            Phase::DraggingSelection { .. } | Phase::Editing => self.selection,
        }
        .clamp(w, h);

        // 1. Copy pre-dimmed desktop background in one flat memcpy.
        let dst = self.dib.as_mut_slice();
        dst.copy_from_slice(&self.dimmed);

        // 2. Restore bright crisp original pixels inside active selection rect.
        if !active_rect.is_empty() {
            let row_bytes = active_rect.width() as usize * 4;
            for y in active_rect.top..active_rect.bottom {
                let off = y as usize * stride + active_rect.left as usize * 4;
                dst[off..off + row_bytes]
                    .copy_from_slice(&self.desktop.bgra[off..off + row_bytes]);
            }
        }

        // 3. Render committed + in-progress annotations clipped to selection.
        if self.phase == Phase::Editing && !active_rect.is_empty() {
            render_annotations(dst, w, h, 0.0, 0.0, &self.annotations, Some(active_rect));
            if let Some(ref cur) = self.drawing {
                render_annotations(
                    dst,
                    w,
                    h,
                    0.0,
                    0.0,
                    std::slice::from_ref(cur),
                    Some(active_rect),
                );
            }
        }

        // 4. Selection border, handles, size badge, magnifier, and toolbars.
        if let Some(mut pixmap) = PixmapMut::from_bytes(dst, w as u32, h as u32) {
            if !active_rect.is_empty() {
                draw_selection_chrome(
                    &mut pixmap,
                    active_rect,
                    self.phase == Phase::Editing,
                );
            }
            if self.phase == Phase::Editing {
                draw_toolbar(
                    &mut pixmap,
                    self.toolbar_rect,
                    &self.toolbar_buttons,
                    self.tool,
                    self.hovered_action,
                    !self.annotations.is_empty(),
                    !self.redo_stack.is_empty(),
                );
                if !self.subbar_rect.is_empty() {
                    draw_subbar(
                        &mut pixmap,
                        self.subbar_rect,
                        &self.subbar_buttons,
                        self.stroke_size,
                        self.color_idx,
                        self.mosaic_style,
                    );
                }
            }
        }

        // Text labels on selection size pill, mosaic mode pills, hover tooltip, and magnifier loupe.
        if !active_rect.is_empty() {
            draw_size_pill(dst, w, h, active_rect);
        }

        if self.phase == Phase::Editing {
            if self.tool == ToolKind::Mosaic && !self.subbar_rect.is_empty() {
                draw_mosaic_mode_labels(dst, w, h, &self.subbar_buttons);
            }
            if let Some(act) = self.hovered_action
                && let Some(btn) = self.toolbar_buttons.iter().find(|b| b.action == act)
            {
                draw_tooltip_pill(dst, w, h, btn.rect, &action_tooltip(act));
            }
        } else {
            // Hover or dragging selection: draw live 1:1 pixel magnifier loupe + color info.
            let mon = self.desktop.monitor_at(self.cursor_x, self.cursor_y);
            draw_magnifier(
                dst,
                &self.desktop,
                self.cursor_x,
                self.cursor_y,
                active_rect,
                mon,
            );
        }
    }
}

fn action_tooltip(action: ToolbarAction) -> String {
    match action {
        ToolbarAction::Tool(ToolKind::Rect) => tr!("screenshot.tool.rect"),
        ToolbarAction::Tool(ToolKind::Ellipse) => tr!("screenshot.tool.ellipse"),
        ToolbarAction::Tool(ToolKind::Line) => tr!("screenshot.tool.line"),
        ToolbarAction::Tool(ToolKind::Arrow) => tr!("screenshot.tool.arrow"),
        ToolbarAction::Tool(ToolKind::Pen) => tr!("screenshot.tool.pen"),
        ToolbarAction::Tool(ToolKind::Highlighter) => tr!("screenshot.tool.highlighter"),
        ToolbarAction::Tool(ToolKind::Mosaic) => tr!("screenshot.tool.mosaic"),
        ToolbarAction::Tool(ToolKind::Text) => tr!("screenshot.tool.text"),
        ToolbarAction::Tool(ToolKind::Step) => tr!("screenshot.tool.step"),
        ToolbarAction::Tool(ToolKind::Select) => tr!("screenshot.tool.select"),
        ToolbarAction::Undo => tr!("screenshot.action.undo"),
        ToolbarAction::Redo => tr!("screenshot.action.redo"),
        ToolbarAction::Pin => tr!("screenshot.action.pin"),
        ToolbarAction::Ocr => tr!("screenshot.action.ocr"),
        ToolbarAction::Save => tr!("screenshot.action.save"),
        ToolbarAction::Cancel => tr!("screenshot.action.cancel"),
        ToolbarAction::Copy => tr!("screenshot.action.copy"),
    }
}

unsafe extern "system" fn overlay_wnd_proc(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        overlay_wnd_proc_inner(hwnd, msg, wparam, lparam)
    })) {
        Ok(res) => res,
        Err(payload) => {
            log::error!("screenshot overlay wnd_proc panicked: {payload:?}");
            unsafe {
                let _ = ReleaseCapture();
                let _ = DestroyWindow(hwnd);
            }
            LRESULT(0)
        }
    }
}

fn overlay_wnd_proc_inner(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    let lx = (lparam.0 & 0xFFFF) as i16 as i32;
    let ly = ((lparam.0 >> 16) & 0xFFFF) as i16 as i32;

    match msg {
        WM_ERASEBKGND => LRESULT(1),
        WM_CTLCOLOREDIT => {
            let hdc = HDC(wparam.0 as *mut _);
            ACTIVE_OVERLAY.with(|slot| {
                if let Ok(borrow) = slot.try_borrow()
                    && let Some(ref st) = *borrow
                    && let Some(ref edit) = st.text_edit
                {
                    let c = edit.color;
                    let colorref = COLORREF(
                        u32::from(c.r) | (u32::from(c.g) << 8) | (u32::from(c.b) << 16),
                    );
                    unsafe {
                        let _ = SetTextColor(hdc, colorref);
                        let _ = SetBkColor(hdc, COLORREF(0x0022_1C19));
                    }
                    return LRESULT(edit.bg_brush.0 as isize);
                }
                LRESULT(0)
            })
        }
        WM_SETCURSOR => {
            let cursor_id = ACTIVE_OVERLAY.with(|slot| {
                let Ok(borrow) = slot.try_borrow() else {
                    return IDC_CROSS;
                };
                let Some(st) = borrow.as_ref() else {
                    return IDC_CROSS;
                };
                if st.toolbar_rect.contains(st.cursor_x, st.cursor_y)
                    || st.subbar_rect.contains(st.cursor_x, st.cursor_y)
                {
                    return IDC_HAND;
                }
                if st.phase == Phase::Editing {
                    if let Some(h) = st.hit_resize_handle(st.cursor_x, st.cursor_y) {
                        return match h {
                            ResizeHandle::Move => IDC_SIZEALL,
                            ResizeHandle::NW | ResizeHandle::SE => IDC_SIZENWSE,
                            ResizeHandle::NE | ResizeHandle::SW => IDC_SIZENESW,
                            ResizeHandle::N | ResizeHandle::S => IDC_SIZENS,
                            ResizeHandle::E | ResizeHandle::W => IDC_SIZEWE,
                        };
                    }
                    if st.selection.contains(st.cursor_x, st.cursor_y) {
                        return match st.tool {
                            ToolKind::Text => IDC_IBEAM,
                            ToolKind::Select => IDC_ARROW,
                            _ => IDC_CROSS,
                        };
                    }
                }
                IDC_CROSS
            });
            if let Ok(cur) = unsafe { LoadCursorW(None, cursor_id) } {
                unsafe {
                    SetCursor(Some(cur));
                }
            }
            LRESULT(1)
        }
        WM_PAINT => {
            let mut ps = PAINTSTRUCT::default();
            let hdc = unsafe { BeginPaint(hwnd, &mut ps) };
            ACTIVE_OVERLAY.with(|slot| {
                if let Ok(mut borrow) = slot.try_borrow_mut()
                    && let Some(st) = borrow.as_mut()
                {
                    st.render_frame();
                    unsafe {
                        let _ = BitBlt(
                            hdc,
                            0,
                            0,
                            st.desktop.width,
                            st.desktop.height,
                            Some(st.dib.dc),
                            0,
                            0,
                            SRCCOPY,
                        );
                    }
                }
            });
            let _ = unsafe { EndPaint(hwnd, &mut ps) };
            LRESULT(0)
        }
        WM_LBUTTONDOWN => {
            ACTIVE_OVERLAY.with(|slot| {
                let Ok(mut borrow) = slot.try_borrow_mut() else {
                    return;
                };
                let Some(st) = borrow.as_mut() else { return };
                st.cursor_x = lx;
                st.cursor_y = ly;

                // Toolbar / subbar hits take priority.
                if let Some(btn) = st
                    .toolbar_buttons
                    .iter()
                    .copied()
                    .find(|b| b.rect.contains(lx, ly))
                {
                    st.execute_toolbar_action(btn.action);
                    return;
                }
                if let Some(btn) = st
                    .subbar_buttons
                    .iter()
                    .copied()
                    .find(|b| b.rect.contains(lx, ly))
                {
                    st.execute_sub_action(btn.action);
                    return;
                }

                // Commit any open text box when clicking elsewhere.
                if st.text_edit.is_some() {
                    st.commit_text_edit();
                    st.repaint();
                    if st.tool != ToolKind::Text {
                        return;
                    }
                }

                match st.phase {
                    Phase::Hover => {
                        st.phase = Phase::DraggingSelection {
                            start_x: lx,
                            start_y: ly,
                        };
                        st.selection = RectI::new(lx, ly, lx, ly);
                        unsafe {
                            SetCapture(hwnd);
                        }
                        st.repaint();
                    }
                    Phase::Editing => {
                        if let Some(handle) = st.hit_resize_handle(lx, ly) {
                            st.resizing = Some((handle, lx, ly, st.selection));
                            unsafe {
                                SetCapture(hwnd);
                            }
                            return;
                        }
                        if st.tool.is_drawing() && st.selection.contains(lx, ly) {
                            let fx = lx as f32;
                            let fy = ly as f32;
                            let color = st.current_color();
                            let sw = st.stroke_size.stroke_width();
                            match st.tool {
                                ToolKind::Text => {
                                    st.start_text_edit(lx, ly);
                                }
                                ToolKind::Step => {
                                    let num = st.next_step;
                                    st.next_step += 1;
                                    st.annotations.push(Annotation::Step {
                                        x: fx,
                                        y: fy,
                                        number: num,
                                        color,
                                        radius: st.stroke_size.step_radius(),
                                    });
                                    st.redo_stack.clear();
                                    st.repaint();
                                }
                                ToolKind::Rect => {
                                    st.draw_origin = (fx, fy);
                                    st.drawing = Some(Annotation::Rect {
                                        x0: fx,
                                        y0: fy,
                                        x1: fx,
                                        y1: fy,
                                        color,
                                        width: sw,
                                    });
                                    unsafe { SetCapture(hwnd); }
                                }
                                ToolKind::Ellipse => {
                                    st.draw_origin = (fx, fy);
                                    st.drawing = Some(Annotation::Ellipse {
                                        x0: fx,
                                        y0: fy,
                                        x1: fx,
                                        y1: fy,
                                        color,
                                        width: sw,
                                    });
                                    unsafe { SetCapture(hwnd); }
                                }
                                ToolKind::Line => {
                                    st.draw_origin = (fx, fy);
                                    st.drawing = Some(Annotation::Line {
                                        x0: fx,
                                        y0: fy,
                                        x1: fx,
                                        y1: fy,
                                        color,
                                        width: sw,
                                    });
                                    unsafe { SetCapture(hwnd); }
                                }
                                ToolKind::Arrow => {
                                    st.draw_origin = (fx, fy);
                                    st.drawing = Some(Annotation::Arrow {
                                        x0: fx,
                                        y0: fy,
                                        x1: fx,
                                        y1: fy,
                                        color,
                                        width: sw,
                                    });
                                    unsafe { SetCapture(hwnd); }
                                }
                                ToolKind::Pen => {
                                    st.drawing = Some(Annotation::Pen {
                                        points: vec![(fx, fy)],
                                        color,
                                        width: sw,
                                    });
                                    unsafe { SetCapture(hwnd); }
                                }
                                ToolKind::Highlighter => {
                                    st.drawing = Some(Annotation::Highlighter {
                                        points: vec![(fx, fy)],
                                        color,
                                        width: st.stroke_size.highlighter_width(),
                                    });
                                    unsafe { SetCapture(hwnd); }
                                }
                                ToolKind::Mosaic => {
                                    st.drawing = Some(Annotation::Mosaic {
                                        points: vec![(fx, fy)],
                                        radius: st.stroke_size.mosaic_brush_radius(),
                                        block: st.stroke_size.mosaic_block(),
                                        style: st.mosaic_style,
                                    });
                                    unsafe { SetCapture(hwnd); }
                                }
                                ToolKind::Select => {}
                            }
                            st.repaint();
                        }
                    }
                    Phase::DraggingSelection { .. } => {}
                }
            });
            LRESULT(0)
        }
        WM_MOUSEMOVE => {
            ACTIVE_OVERLAY.with(|slot| {
                let Ok(mut borrow) = slot.try_borrow_mut() else {
                    return;
                };
                let Some(st) = borrow.as_mut() else { return };
                st.cursor_x = lx.clamp(0, st.desktop.width - 1);
                st.cursor_y = ly.clamp(0, st.desktop.height - 1);

                match st.phase {
                    Phase::Hover => {
                        st.snapped = st.desktop.snap_at(st.cursor_x, st.cursor_y);
                        st.repaint();
                    }
                    Phase::DraggingSelection { start_x, start_y } => {
                        st.selection =
                            RectI::normalized(start_x, start_y, st.cursor_x, st.cursor_y)
                                .clamp(st.desktop.width, st.desktop.height);
                        st.repaint();
                    }
                    Phase::Editing => {
                        if let Some((handle, ox, oy, orig)) = st.resizing {
                            let dx = st.cursor_x - ox;
                            let dy = st.cursor_y - oy;
                            let w = st.desktop.width;
                            let h = st.desktop.height;
                            let next = match handle {
                                ResizeHandle::Move => {
                                    let bw = orig.width();
                                    let bh = orig.height();
                                    let nl = (orig.left + dx).clamp(0, (w - bw).max(0));
                                    let nt = (orig.top + dy).clamp(0, (h - bh).max(0));
                                    RectI::new(nl, nt, nl + bw, nt + bh)
                                }
                                ResizeHandle::NW => {
                                    RectI::normalized(orig.left + dx, orig.top + dy, orig.right, orig.bottom)
                                }
                                ResizeHandle::NE => {
                                    RectI::normalized(orig.left, orig.top + dy, orig.right + dx, orig.bottom)
                                }
                                ResizeHandle::SE => {
                                    RectI::normalized(orig.left, orig.top, orig.right + dx, orig.bottom + dy)
                                }
                                ResizeHandle::SW => {
                                    RectI::normalized(orig.left + dx, orig.top, orig.right, orig.bottom + dy)
                                }
                                ResizeHandle::N => {
                                    RectI::normalized(orig.left, orig.top + dy, orig.right, orig.bottom)
                                }
                                ResizeHandle::S => {
                                    RectI::normalized(orig.left, orig.top, orig.right, orig.bottom + dy)
                                }
                                ResizeHandle::W => {
                                    RectI::normalized(orig.left + dx, orig.top, orig.right, orig.bottom)
                                }
                                ResizeHandle::E => {
                                    RectI::normalized(orig.left, orig.top, orig.right + dx, orig.bottom)
                                }
                            }
                            .clamp(w, h);
                            if next.width() >= 8 && next.height() >= 8 {
                                st.selection = next;
                                st.rebuild_toolbar_layout();
                                st.repaint();
                            }
                            return;
                        }

                        if st.drawing.is_some() {
                            let shift = unsafe { GetAsyncKeyState(i32::from(VK_SHIFT.0)) < 0 };
                            let fx = st.cursor_x as f32;
                            let fy = st.cursor_y as f32;
                            let (ox, oy) = st.draw_origin;
                            if let Some(ref mut ann) = st.drawing {
                                match ann {
                                    Annotation::Rect { x1, y1, .. }
                                    | Annotation::Ellipse { x1, y1, .. } => {
                                        let (nx, ny) = if shift {
                                            snap_square(ox, oy, fx, fy)
                                        } else {
                                            (fx, fy)
                                        };
                                        *x1 = nx;
                                        *y1 = ny;
                                    }
                                    Annotation::Line { x1, y1, .. }
                                    | Annotation::Arrow { x1, y1, .. } => {
                                        let (nx, ny) = if shift {
                                            snap_45(ox, oy, fx, fy)
                                        } else {
                                            (fx, fy)
                                        };
                                        *x1 = nx;
                                        *y1 = ny;
                                    }
                                    Annotation::Pen { points, .. }
                                    | Annotation::Highlighter { points, .. }
                                    | Annotation::Mosaic { points, .. } => {
                                        let push = points
                                            .last()
                                            .map(|&(px, py)| {
                                                let d = (fx - px).hypot(fy - py);
                                                d >= 2.0
                                            })
                                            .unwrap_or(true);
                                        if push {
                                            points.push((fx, fy));
                                        }
                                    }
                                    _ => {}
                                }
                            }
                            st.repaint();
                            return;
                        }

                        let hovered = st
                            .toolbar_buttons
                            .iter()
                            .find(|b| b.rect.contains(st.cursor_x, st.cursor_y))
                            .map(|b| b.action);
                        if hovered != st.hovered_action {
                            st.hovered_action = hovered;
                            st.repaint();
                        }
                    }
                }
            });
            LRESULT(0)
        }
        WM_LBUTTONUP => {
            ACTIVE_OVERLAY.with(|slot| {
                let Ok(mut borrow) = slot.try_borrow_mut() else {
                    return;
                };
                let Some(st) = borrow.as_mut() else { return };
                unsafe {
                    let _ = ReleaseCapture();
                }

                if let Phase::DraggingSelection { .. } = st.phase {
                    // Single click without drag picks the auto-snapped window!
                    if st.selection.width() < 6 || st.selection.height() < 6 {
                        st.selection = st.snapped;
                    }
                    if !st.selection.is_empty() {
                        st.phase = Phase::Editing;
                        st.rebuild_toolbar_layout();
                    } else {
                        st.phase = Phase::Hover;
                    }
                    st.repaint();
                    return;
                }

                if st.resizing.take().is_some() {
                    st.rebuild_toolbar_layout();
                    st.repaint();
                    return;
                }

                if let Some(ann) = st.drawing.take() {
                    let keep = match &ann {
                        Annotation::Rect { x0, y0, x1, y1, .. }
                        | Annotation::Ellipse { x0, y0, x1, y1, .. } => {
                            (x1 - x0).abs() >= 3.0 || (y1 - y0).abs() >= 3.0
                        }
                        Annotation::Line { x0, y0, x1, y1, .. }
                        | Annotation::Arrow { x0, y0, x1, y1, .. } => {
                            (x1 - x0).hypot(y1 - y0) >= 4.0
                        }
                        _ => true,
                    };
                    if keep {
                        st.annotations.push(ann);
                        st.redo_stack.clear();
                    }
                    st.repaint();
                }
            });
            LRESULT(0)
        }
        WM_LBUTTONDBLCLK => {
            ACTIVE_OVERLAY.with(|slot| {
                let Ok(mut borrow) = slot.try_borrow_mut() else {
                    return;
                };
                let Some(st) = borrow.as_mut() else { return };
                if st.phase == Phase::Editing
                    && st.tool == ToolKind::Select
                    && st.selection.contains(lx, ly)
                    && !st.toolbar_rect.contains(lx, ly)
                    && !st.subbar_rect.contains(lx, ly)
                {
                    st.action_copy();
                }
            });
            LRESULT(0)
        }
        WM_RBUTTONUP => {
            ACTIVE_OVERLAY.with(|slot| {
                let Ok(mut borrow) = slot.try_borrow_mut() else {
                    return;
                };
                let Some(st) = borrow.as_mut() else { return };
                if st.text_edit.is_some() {
                    st.cancel_text_edit();
                    st.repaint();
                } else if st.phase == Phase::Editing {
                    // Right-click resets selection back to Hover mode (Snipaste convention).
                    st.annotations.clear();
                    st.redo_stack.clear();
                    st.drawing = None;
                    st.next_step = 1;
                    st.tool = ToolKind::Select;
                    st.selection = RectI::default();
                    st.phase = Phase::Hover;
                    st.rebuild_toolbar_layout();
                    st.snapped = st.desktop.snap_at(st.cursor_x, st.cursor_y);
                    st.repaint();
                } else {
                    st.close();
                }
            });
            LRESULT(0)
        }
        WM_KEYDOWN => {
            let vk = wparam.0 as u16;
            let ctrl = unsafe { GetAsyncKeyState(i32::from(VK_CONTROL.0)) < 0 };
            let shift = unsafe { GetAsyncKeyState(i32::from(VK_SHIFT.0)) < 0 };

            ACTIVE_OVERLAY.with(|slot| {
                let Ok(mut borrow) = slot.try_borrow_mut() else {
                    return;
                };
                let Some(st) = borrow.as_mut() else { return };

                if vk == VK_ESCAPE.0 {
                    if st.text_edit.is_some() {
                        st.cancel_text_edit();
                        st.repaint();
                    } else {
                        st.close();
                    }
                    return;
                }

                // Pixel-precise cursor/selection nudging with arrow keys.
                let nudge = match vk {
                    k if k == VK_LEFT.0 => Some((-1, 0)),
                    k if k == VK_RIGHT.0 => Some((1, 0)),
                    k if k == VK_UP.0 => Some((0, -1)),
                    k if k == VK_DOWN.0 => Some((0, 1)),
                    _ => None,
                };
                if let Some((dx, dy)) = nudge {
                    if st.phase == Phase::Hover {
                        let nx = (st.cursor_x + dx).clamp(0, st.desktop.width - 1);
                        let ny = (st.cursor_y + dy).clamp(0, st.desktop.height - 1);
                        st.cursor_x = nx;
                        st.cursor_y = ny;
                        let _ = unsafe {
                            SetCursorPos(st.desktop.origin_x + nx, st.desktop.origin_y + ny)
                        };
                        st.snapped = st.desktop.snap_at(nx, ny);
                        st.repaint();
                    } else if st.phase == Phase::Editing {
                        let step = if shift { 10 } else { 1 };
                        let moved = st.selection.translate(dx * step, dy * step);
                        if moved.left >= 0
                            && moved.top >= 0
                            && moved.right <= st.desktop.width
                            && moved.bottom <= st.desktop.height
                        {
                            st.selection = moved;
                            st.rebuild_toolbar_layout();
                            st.repaint();
                        }
                    }
                    return;
                }

                // Hover phase: color picker copy (`C` / `Shift+C`) and full-monitor select (`F` / `Ctrl+A`).
                if st.phase == Phase::Hover {
                    if vk == b'C' as u16 {
                        let (r, g, b) = st.desktop.pixel_rgb(st.cursor_x, st.cursor_y);
                        let code = if shift {
                            format!("rgb({r}, {g}, {b})")
                        } else {
                            format!("#{r:02X}{g:02X}{b:02X}")
                        };
                        let _ = clipboard::copy_text(&code);
                        st.close();
                        show_pill_notice(&tr!("screenshot.toast.colorCopied", color = code));
                        return;
                    }
                    if vk == b'F' as u16 || (ctrl && vk == b'A' as u16) {
                        st.selection = st.desktop.monitor_at(st.cursor_x, st.cursor_y);
                        st.phase = Phase::Editing;
                        st.rebuild_toolbar_layout();
                        st.repaint();
                        return;
                    }
                    return;
                }

                // Editing phase shortcuts.
                if st.phase == Phase::Editing {
                    if vk == VK_RETURN.0 || (ctrl && vk == b'C' as u16) {
                        st.action_copy();
                    } else if ctrl && vk == b'S' as u16 {
                        st.action_save();
                    } else if ctrl && vk == b'Z' as u16 {
                        if shift {
                            st.redo();
                        } else {
                            st.undo();
                        }
                    } else if ctrl && vk == b'Y' as u16 {
                        st.redo();
                    } else if vk == VK_F3.0 || vk == b'P' as u16 {
                        st.action_pin();
                    } else if vk == b'O' as u16 {
                        st.action_ocr();
                    } else if vk == b'F' as u16 || (ctrl && vk == b'A' as u16) {
                        st.selection = st.desktop.monitor_at(st.cursor_x, st.cursor_y);
                        st.rebuild_toolbar_layout();
                        st.repaint();
                    } else {
                        let tool = match vk {
                            k if k == b'1' as u16 => Some(ToolKind::Rect),
                            k if k == b'2' as u16 => Some(ToolKind::Ellipse),
                            k if k == b'3' as u16 => Some(ToolKind::Line),
                            k if k == b'4' as u16 => Some(ToolKind::Arrow),
                            k if k == b'5' as u16 => Some(ToolKind::Pen),
                            k if k == b'6' as u16 => Some(ToolKind::Highlighter),
                            k if k == b'7' as u16 => Some(ToolKind::Mosaic),
                            k if k == b'8' as u16 => Some(ToolKind::Text),
                            k if k == b'9' as u16 => Some(ToolKind::Step),
                            _ => None,
                        };
                        if let Some(t) = tool {
                            st.execute_toolbar_action(ToolbarAction::Tool(t));
                        }
                    }
                }
            });
            LRESULT(0)
        }
        WM_DESTROY => {
            unsafe {
                PostQuitMessage(0);
            }
            LRESULT(0)
        }
        _ => unsafe { DefWindowProcW(hwnd, msg, wparam, lparam) },
    }
}

// ---- Vector UI Chrome (Border, Handles, Fluent Toolbar, Icons, Magnifier) ----

fn fill_rounded_rect(pixmap: &mut PixmapMut<'_>, r: RectI, radius: f32, color: Color) {
    let x0 = r.left as f32;
    let y0 = r.top as f32;
    let x1 = r.right as f32;
    let y1 = r.bottom as f32;
    let rad = radius.min((x1 - x0) * 0.5).min((y1 - y0) * 0.5).max(0.0);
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
        let mut paint = Paint::default();
        paint.set_color(color);
        paint.anti_alias = true;
        pixmap.fill_path(&path, &paint, FillRule::Winding, Transform::identity(), None);
    }
}

fn stroke_rounded_rect(pixmap: &mut PixmapMut<'_>, r: RectI, radius: f32, width: f32, color: Color) {
    let x0 = r.left as f32 + 0.5;
    let y0 = r.top as f32 + 0.5;
    let x1 = r.right as f32 - 0.5;
    let y1 = r.bottom as f32 - 0.5;
    let rad = radius.min((x1 - x0) * 0.5).min((y1 - y0) * 0.5).max(0.0);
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
        let mut paint = Paint::default();
        paint.set_color(color);
        paint.anti_alias = true;
        let stroke = Stroke {
            width,
            ..Default::default()
        };
        pixmap.stroke_path(&path, &paint, &stroke, Transform::identity(), None);
    }
}

fn draw_selection_chrome(pixmap: &mut PixmapMut<'_>, r: RectI, show_handles: bool) {
    let accent = Rgb::new(56, 189, 248);
    if let Some(rect) = Rect::from_ltrb(
        r.left as f32 - 0.5,
        r.top as f32 - 0.5,
        r.right as f32 + 0.5,
        r.bottom as f32 + 0.5,
    ) {
        let path = PathBuilder::from_rect(rect);
        let mut paint = Paint::default();
        paint.set_color(accent.to_bgra_skia(255));
        let stroke = Stroke {
            width: 2.0,
            ..Default::default()
        };
        pixmap.stroke_path(&path, &paint, &stroke, Transform::identity(), None);
    }

    if show_handles {
        let mx = (r.left + r.right) / 2;
        let my = (r.top + r.bottom) / 2;
        let pts = [
            (r.left, r.top),
            (mx, r.top),
            (r.right, r.top),
            (r.right, my),
            (r.right, r.bottom),
            (mx, r.bottom),
            (r.left, r.bottom),
            (r.left, my),
        ];
        for (hx, hy) in pts {
            let hr = RectI::new(
                hx - HANDLE_HALF,
                hy - HANDLE_HALF,
                hx + HANDLE_HALF + 1,
                hy + HANDLE_HALF + 1,
            );
            fill_rounded_rect(pixmap, hr, 2.0, Rgb::new(255, 255, 255).to_bgra_skia(255));
            stroke_rounded_rect(pixmap, hr, 2.0, 1.5, accent.to_bgra_skia(255));
        }
    }
}

fn draw_size_pill(bgra: &mut [u8], w: i32, h: i32, sel: RectI) {
    let label = format!("{} × {}", sel.width(), sel.height());
    let pill_w = (label.len() as i32 * 8 + 18).clamp(76, 160);
    let pill_h = 24;
    let px = sel.left.clamp(6, (w - pill_w - 6).max(6));
    let py = if sel.top >= pill_h + 8 {
        sel.top - pill_h - 6
    } else {
        (sel.top + 6).clamp(6, (h - pill_h - 6).max(6))
    };
    let pill = RectI::new(px, py, px + pill_w, py + pill_h);
    if let Some(mut pixmap) = PixmapMut::from_bytes(bgra, w as u32, h as u32) {
        fill_rounded_rect(&mut pixmap, pill, 5.0, Rgb::new(15, 23, 42).to_bgra_skia(225));
        stroke_rounded_rect(&mut pixmap, pill, 5.0, 1.0, Rgb::new(71, 85, 105).to_bgra_skia(200));
    }
    draw_gdi_text(
        bgra,
        w,
        h,
        px + 9,
        py + 4,
        &label,
        Rgb::new(248, 250, 252),
        14,
        pill,
    );
}

fn draw_tooltip_pill(bgra: &mut [u8], w: i32, h: i32, btn: RectI, text: &str) {
    let char_w = text
        .chars()
        .map(|c| if c.is_ascii() { 7 } else { 13 })
        .sum::<i32>();
    let pill_w = (char_w + 18).clamp(48, 260);
    let pill_h = 26;
    let cx = (btn.left + btn.right) / 2;
    let px = (cx - pill_w / 2).clamp(8, (w - pill_w - 8).max(8));
    let py = if btn.top >= pill_h + 10 {
        btn.top - pill_h - 8
    } else {
        (btn.bottom + 8).min(h - pill_h - 8)
    };
    let pill = RectI::new(px, py, px + pill_w, py + pill_h);
    if let Some(mut pixmap) = PixmapMut::from_bytes(bgra, w as u32, h as u32) {
        fill_rounded_rect(&mut pixmap, pill, 6.0, Rgb::new(15, 23, 42).to_bgra_skia(238));
        stroke_rounded_rect(&mut pixmap, pill, 6.0, 1.0, Rgb::new(100, 116, 139).to_bgra_skia(180));
    }
    draw_gdi_text(
        bgra,
        w,
        h,
        px + 9,
        py + 5,
        text,
        Rgb::new(248, 250, 252),
        14,
        pill,
    );
}

fn draw_toolbar(
    pixmap: &mut PixmapMut<'_>,
    bar: RectI,
    buttons: &[ToolbarButton],
    active_tool: ToolKind,
    hovered: Option<ToolbarAction>,
    can_undo: bool,
    can_redo: bool,
) {
    // Fluent dark elevated pill container.
    fill_rounded_rect(pixmap, bar, 9.0, Rgb::new(24, 28, 36).to_bgra_skia(242));
    stroke_rounded_rect(pixmap, bar, 9.0, 1.0, Rgb::new(71, 85, 105).to_bgra_skia(190));

    // Vertical separators before Undo (idx 9) and before Pin (idx 11).
    for sep_idx in [9usize, 11usize] {
        if let Some(btn) = buttons.get(sep_idx) {
            let sx = btn.rect.left - 5;
            let sep = RectI::new(sx, bar.top + 10, sx + 1, bar.bottom - 10);
            fill_rounded_rect(pixmap, sep, 0.0, Rgb::new(71, 85, 105).to_bgra_skia(170));
        }
    }

    for btn in buttons {
        let is_active = matches!(btn.action, ToolbarAction::Tool(t) if t == active_tool);
        let is_hover = hovered == Some(btn.action);
        let is_disabled = (btn.action == ToolbarAction::Undo && !can_undo)
            || (btn.action == ToolbarAction::Redo && !can_redo);

        if btn.action == ToolbarAction::Copy {
            let bg = if is_hover {
                Rgb::new(34, 197, 94)
            } else {
                Rgb::new(22, 163, 74)
            };
            fill_rounded_rect(pixmap, btn.rect, 6.0, bg.to_bgra_skia(255));
        } else if is_active {
            fill_rounded_rect(pixmap, btn.rect, 6.0, Rgb::new(14, 165, 233).to_bgra_skia(235));
        } else if is_hover && !is_disabled {
            let hover_bg = if btn.action == ToolbarAction::Cancel {
                Rgb::new(220, 38, 38)
            } else {
                Rgb::new(51, 65, 85)
            };
            fill_rounded_rect(pixmap, btn.rect, 6.0, hover_bg.to_bgra_skia(230));
        }

        let icon_color = if is_disabled {
            Rgb::new(100, 116, 139)
        } else {
            Rgb::new(241, 245, 249)
        };
        draw_toolbar_icon(pixmap, btn.rect, btn.action, icon_color);
    }
}

fn draw_toolbar_icon(pixmap: &mut PixmapMut<'_>, r: RectI, action: ToolbarAction, color: Rgb) {
    let cx = (r.left + r.right) as f32 * 0.5;
    let cy = (r.top + r.bottom) as f32 * 0.5;
    let mut paint = Paint::default();
    paint.set_color(color.to_bgra_skia(255));
    paint.anti_alias = true;
    let stroke = Stroke {
        width: 1.9,
        line_cap: LineCap::Round,
        line_join: LineJoin::Round,
        ..Default::default()
    };

    match action {
        ToolbarAction::Tool(ToolKind::Rect) => {
            if let Some(rr) = Rect::from_ltrb(cx - 8.0, cy - 6.0, cx + 8.0, cy + 6.0) {
                pixmap.stroke_path(
                    &PathBuilder::from_rect(rr),
                    &paint,
                    &stroke,
                    Transform::identity(),
                    None,
                );
            }
        }
        ToolbarAction::Tool(ToolKind::Ellipse) => {
            if let Some(rr) = Rect::from_ltrb(cx - 8.0, cy - 6.5, cx + 8.0, cy + 6.5)
                && let Some(p) = PathBuilder::from_oval(rr)
            {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Tool(ToolKind::Line) => {
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 7.5, cy + 6.5);
            pb.line_to(cx + 7.5, cy - 6.5);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Tool(ToolKind::Arrow) => {
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 7.0, cy + 6.5);
            pb.line_to(cx + 7.0, cy - 6.5);
            pb.move_to(cx + 1.0, cy - 6.5);
            pb.line_to(cx + 7.0, cy - 6.5);
            pb.line_to(cx + 7.0, cy - 0.5);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Tool(ToolKind::Pen) => {
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 7.5, cy + 4.5);
            pb.cubic_to(cx - 3.5, cy - 8.0, cx + 2.0, cy + 8.0, cx + 7.5, cy - 4.5);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Tool(ToolKind::Highlighter) => {
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 6.0, cy + 4.0);
            pb.line_to(cx + 4.0, cy - 6.0);
            pb.line_to(cx + 7.5, cy - 2.5);
            pb.line_to(cx - 2.5, cy + 7.5);
            pb.close();
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
            let mut bar = PathBuilder::new();
            bar.move_to(cx - 7.5, cy + 8.0);
            bar.line_to(cx + 7.5, cy + 8.0);
            if let Some(p) = bar.finish() {
                let mut hi = Paint::default();
                hi.set_color(Rgb::new(250, 204, 21).to_bgra_skia(255));
                pixmap.stroke_path(&p, &hi, &Stroke { width: 2.5, ..stroke }, Transform::identity(), None);
            }
        }
        ToolbarAction::Tool(ToolKind::Mosaic) => {
            // 3x3 checkerboard grid icon.
            for row in 0..3 {
                for col in 0..3 {
                    if (row + col) % 2 == 0 {
                        let x = cx - 7.5 + col as f32 * 5.0;
                        let y = cy - 7.5 + row as f32 * 5.0;
                        if let Some(rr) = Rect::from_xywh(x, y, 4.5, 4.5) {
                            pixmap.fill_path(
                                &PathBuilder::from_rect(rr),
                                &paint,
                                FillRule::Winding,
                                Transform::identity(),
                                None,
                            );
                        }
                    }
                }
            }
        }
        ToolbarAction::Tool(ToolKind::Text) => {
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 6.5, cy - 6.5);
            pb.line_to(cx + 6.5, cy - 6.5);
            pb.move_to(cx, cy - 6.5);
            pb.line_to(cx, cy + 7.0);
            pb.move_to(cx - 3.0, cy + 7.0);
            pb.line_to(cx + 3.0, cy + 7.0);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Tool(ToolKind::Step) => {
            if let Some(c) = PathBuilder::from_circle(cx, cy, 7.5) {
                pixmap.stroke_path(&c, &paint, &stroke, Transform::identity(), None);
            }
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 1.5, cy - 2.5);
            pb.line_to(cx + 0.5, cy - 4.0);
            pb.line_to(cx + 0.5, cy + 4.0);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Undo => {
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 2.0, cy - 6.0);
            pb.line_to(cx - 7.0, cy - 1.5);
            pb.line_to(cx - 2.0, cy + 3.0);
            pb.move_to(cx - 6.5, cy - 1.5);
            pb.line_to(cx + 3.5, cy - 1.5);
            pb.quad_to(cx + 7.5, cy - 1.5, cx + 7.5, cy + 2.5);
            pb.quad_to(cx + 7.5, cy + 6.0, cx + 3.0, cy + 6.0);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Redo => {
            let mut pb = PathBuilder::new();
            pb.move_to(cx + 2.0, cy - 6.0);
            pb.line_to(cx + 7.0, cy - 1.5);
            pb.line_to(cx + 2.0, cy + 3.0);
            pb.move_to(cx + 6.5, cy - 1.5);
            pb.line_to(cx - 3.5, cy - 1.5);
            pb.quad_to(cx - 7.5, cy - 1.5, cx - 7.5, cy + 2.5);
            pb.quad_to(cx - 7.5, cy + 6.0, cx - 3.0, cy + 6.0);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Pin => {
            // Thumbtack icon.
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 4.5, cy - 7.0);
            pb.line_to(cx + 4.5, cy - 7.0);
            pb.move_to(cx - 3.0, cy - 7.0);
            pb.line_to(cx - 4.0, cy);
            pb.line_to(cx + 4.0, cy);
            pb.line_to(cx + 3.0, cy - 7.0);
            pb.move_to(cx, cy);
            pb.line_to(cx, cy + 7.5);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Ocr => {
            // Corner brackets + text scan lines.
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 8.0, cy - 3.5);
            pb.line_to(cx - 8.0, cy - 7.5);
            pb.line_to(cx - 4.0, cy - 7.5);
            pb.move_to(cx + 4.0, cy - 7.5);
            pb.line_to(cx + 8.0, cy - 7.5);
            pb.line_to(cx + 8.0, cy - 3.5);
            pb.move_to(cx - 8.0, cy + 3.5);
            pb.line_to(cx - 8.0, cy + 7.5);
            pb.line_to(cx - 4.0, cy + 7.5);
            pb.move_to(cx + 4.0, cy + 7.5);
            pb.line_to(cx + 8.0, cy + 7.5);
            pb.line_to(cx + 8.0, cy + 3.5);
            pb.move_to(cx - 4.5, cy - 2.0);
            pb.line_to(cx + 4.5, cy - 2.0);
            pb.move_to(cx - 4.5, cy + 2.0);
            pb.line_to(cx + 2.5, cy + 2.0);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Save => {
            // Download arrow into tray.
            let mut pb = PathBuilder::new();
            pb.move_to(cx, cy - 7.0);
            pb.line_to(cx, cy + 3.0);
            pb.move_to(cx - 4.0, cy - 0.5);
            pb.line_to(cx, cy + 3.5);
            pb.line_to(cx + 4.0, cy - 0.5);
            pb.move_to(cx - 7.0, cy + 4.5);
            pb.line_to(cx - 7.0, cy + 7.0);
            pb.line_to(cx + 7.0, cy + 7.0);
            pb.line_to(cx + 7.0, cy + 4.5);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Cancel => {
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 5.5, cy - 5.5);
            pb.line_to(cx + 5.5, cy + 5.5);
            pb.move_to(cx + 5.5, cy - 5.5);
            pb.line_to(cx - 5.5, cy + 5.5);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(&p, &paint, &stroke, Transform::identity(), None);
            }
        }
        ToolbarAction::Copy => {
            let mut pb = PathBuilder::new();
            pb.move_to(cx - 6.5, cy + 0.5);
            pb.line_to(cx - 1.5, cy + 5.5);
            pb.line_to(cx + 7.0, cy - 4.5);
            if let Some(p) = pb.finish() {
                pixmap.stroke_path(
                    &p,
                    &paint,
                    &Stroke {
                        width: 2.3,
                        ..stroke
                    },
                    Transform::identity(),
                    None,
                );
            }
        }
        ToolbarAction::Tool(ToolKind::Select) => {}
    }
}

fn draw_subbar(
    pixmap: &mut PixmapMut<'_>,
    bar: RectI,
    buttons: &[SubButton],
    active_size: StrokeSize,
    active_color: usize,
    active_mosaic: MosaicStyle,
) {
    fill_rounded_rect(pixmap, bar, 8.0, Rgb::new(24, 28, 36).to_bgra_skia(242));
    stroke_rounded_rect(pixmap, bar, 8.0, 1.0, Rgb::new(71, 85, 105).to_bgra_skia(190));

    for btn in buttons {
        let cx = (btn.rect.left + btn.rect.right) as f32 * 0.5;
        let cy = (btn.rect.top + btn.rect.bottom) as f32 * 0.5;
        match btn.action {
            SubAction::Size(size) => {
                if size == active_size {
                    fill_rounded_rect(
                        pixmap,
                        btn.rect,
                        5.0,
                        Rgb::new(51, 65, 85).to_bgra_skia(230),
                    );
                }
                let r = match size {
                    StrokeSize::Small => 3.0,
                    StrokeSize::Medium => 5.0,
                    StrokeSize::Large => 7.5,
                };
                if let Some(c) = PathBuilder::from_circle(cx, cy, r) {
                    let mut p = Paint::default();
                    let col = if size == active_size {
                        Rgb::new(56, 189, 248)
                    } else {
                        Rgb::new(203, 213, 225)
                    };
                    p.set_color(col.to_bgra_skia(255));
                    p.anti_alias = true;
                    pixmap.fill_path(&c, &p, FillRule::Winding, Transform::identity(), None);
                }
            }
            SubAction::Color(idx) => {
                let col = PALETTE[idx];
                if idx == active_color
                    && let Some(ring) = PathBuilder::from_circle(cx, cy, 10.2)
                {
                    let mut p = Paint::default();
                    p.set_color(Rgb::new(255, 255, 255).to_bgra_skia(255));
                    p.anti_alias = true;
                    pixmap.fill_path(&ring, &p, FillRule::Winding, Transform::identity(), None);
                }
                if let Some(dot) = PathBuilder::from_circle(cx, cy, 8.2) {
                    let mut p = Paint::default();
                    p.set_color(col.to_bgra_skia(255));
                    p.anti_alias = true;
                    pixmap.fill_path(&dot, &p, FillRule::Winding, Transform::identity(), None);
                }
            }
            SubAction::MosaicMode(mode) => {
                let bg = if mode == active_mosaic {
                    Rgb::new(14, 165, 233)
                } else {
                    Rgb::new(51, 65, 85)
                };
                fill_rounded_rect(pixmap, btn.rect, 5.0, bg.to_bgra_skia(235));
            }
        }
    }
}

fn draw_mosaic_mode_labels(bgra: &mut [u8], w: i32, h: i32, buttons: &[SubButton]) {
    for btn in buttons {
        let SubAction::MosaicMode(mode) = btn.action else {
            continue;
        };
        let label = match mode {
            MosaicStyle::Pixelate => tr!("screenshot.mosaic.pixelate"),
            MosaicStyle::Blur => tr!("screenshot.mosaic.blur"),
        };
        draw_gdi_text(
            bgra,
            w,
            h,
            btn.rect.left + 8,
            btn.rect.top + 6,
            &label,
            Rgb::new(248, 250, 252),
            13,
            btn.rect,
        );
    }
}

/// Draws a Snipaste-style 13×13 pixel magnifier loupe with crosshair and live HEX/RGB readout.
fn draw_magnifier(
    dst: &mut [u8],
    desktop: &CapturedDesktop,
    cx: i32,
    cy: i32,
    active_rect: RectI,
    mon: RectI,
) {
    const GRID: i32 = 13;
    const HALF: i32 = GRID / 2;
    const CELL: i32 = 11;
    const ZOOM_SIZE: i32 = GRID * CELL; // 143px
    const INFO_H: i32 = 64;
    const BOX_W: i32 = ZOOM_SIZE + 2;
    const BOX_H: i32 = ZOOM_SIZE + INFO_H + 2;

    let mut bx = cx + 22;
    let mut by = cy + 22;
    if bx + BOX_W > mon.right - 8 {
        bx = cx - BOX_W - 22;
    }
    if by + BOX_H > mon.bottom - 8 {
        by = cy - BOX_H - 22;
    }
    bx = bx.clamp(mon.left + 4, (mon.right - BOX_W - 4).max(mon.left + 4));
    by = by.clamp(mon.top + 4, (mon.bottom - BOX_H - 4).max(mon.top + 4));

    let stride = desktop.width as usize * 4;
    // Draw zoomed pixel cells directly into `dst` (1:1 crisp nearest-neighbor!).
    for gy in 0..GRID {
        let sy = (cy + gy - HALF).clamp(0, desktop.height - 1);
        for gx in 0..GRID {
            let sx = (cx + gx - HALF).clamp(0, desktop.width - 1);
            let s_idx = sy as usize * stride + sx as usize * 4;
            let px = [
                desktop.bgra[s_idx],
                desktop.bgra[s_idx + 1],
                desktop.bgra[s_idx + 2],
                255,
            ];
            let dx0 = bx + 1 + gx * CELL;
            let dy0 = by + 1 + gy * CELL;
            for py in dy0..(dy0 + CELL) {
                if py < 0 || py >= desktop.height {
                    continue;
                }
                let d_row = py as usize * stride;
                for px_x in dx0..(dx0 + CELL) {
                    if px_x < 0 || px_x >= desktop.width {
                        continue;
                    }
                    let d_idx = d_row + px_x as usize * 4;
                    dst[d_idx..d_idx + 4].copy_from_slice(&px);
                }
            }
        }
    }

    let (r, g, b) = desktop.pixel_rgb(cx, cy);
    let info_rect = RectI::new(bx, by + ZOOM_SIZE + 1, bx + BOX_W, by + BOX_H);
    let outer = RectI::new(bx, by, bx + BOX_W, by + BOX_H);
    let center_cell = RectI::new(
        bx + 1 + HALF * CELL,
        by + 1 + HALF * CELL,
        bx + 1 + (HALF + 1) * CELL,
        by + 1 + (HALF + 1) * CELL,
    );

    if let Some(mut pixmap) = PixmapMut::from_bytes(dst, desktop.width as u32, desktop.height as u32)
    {
        // Subtle crosshair bands across the magnifier.
        let band_h = RectI::new(bx + 1, center_cell.top, bx + 1 + ZOOM_SIZE, center_cell.bottom);
        let band_v = RectI::new(center_cell.left, by + 1, center_cell.right, by + 1 + ZOOM_SIZE);
        fill_rounded_rect(&mut pixmap, band_h, 0.0, Rgb::new(56, 189, 248).to_bgra_skia(55));
        fill_rounded_rect(&mut pixmap, band_v, 0.0, Rgb::new(56, 189, 248).to_bgra_skia(55));
        stroke_rounded_rect(&mut pixmap, center_cell, 0.0, 1.5, Rgb::new(56, 189, 248).to_bgra_skia(255));

        // Info panel & outer border.
        fill_rounded_rect(&mut pixmap, info_rect, 0.0, Rgb::new(15, 23, 42).to_bgra_skia(242));
        stroke_rounded_rect(&mut pixmap, outer, 2.0, 1.5, Rgb::new(100, 116, 139).to_bgra_skia(220));

        // Color swatch dot.
        let swatch = RectI::new(bx + 8, info_rect.top + 8, bx + 20, info_rect.top + 20);
        fill_rounded_rect(&mut pixmap, swatch, 2.0, Rgb::new(r, g, b).to_bgra_skia(255));
        stroke_rounded_rect(&mut pixmap, swatch, 2.0, 1.0, Rgb::new(226, 232, 240).to_bgra_skia(200));
    }

    let hex = format!("#{r:02X}{g:02X}{b:02X}");
    let pos_line = format!("({cx}, {cy})  {}×{}", active_rect.width(), active_rect.height());
    let hint = tr!("screenshot.loupe.hint");

    draw_gdi_text(
        dst,
        desktop.width,
        desktop.height,
        bx + 26,
        info_rect.top + 6,
        &hex,
        Rgb::new(248, 250, 252),
        14,
        info_rect,
    );
    draw_gdi_text(
        dst,
        desktop.width,
        desktop.height,
        bx + 8,
        info_rect.top + 25,
        &pos_line,
        Rgb::new(203, 213, 225),
        12,
        info_rect,
    );
    draw_gdi_text(
        dst,
        desktop.width,
        desktop.height,
        bx + 8,
        info_rect.top + 43,
        &hint,
        Rgb::new(148, 163, 184),
        11,
        info_rect,
    );
}
