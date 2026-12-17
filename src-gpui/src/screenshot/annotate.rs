//! Vector and pixel annotation engine backed by `tiny-skia` and GDI text rendering.
//!
//! All coordinates are stored in virtual-desktop pixel space so adjusting the
//! capture selection keeps annotations anchored to the underlying pixels.

use tiny_skia::{
    Color, FillRule, LineCap, LineJoin, Mask, Paint, PathBuilder, PixmapMut, Rect, Stroke,
    Transform,
};
use windows::Win32::Foundation::RECT;
use windows::Win32::Graphics::Gdi::{
    ANTIALIASED_QUALITY, BI_RGB, BITMAPINFO, BITMAPINFOHEADER, CLIP_DEFAULT_PRECIS,
    CreateCompatibleDC, CreateDIBSection, CreateFontW, DIB_RGB_COLORS, DEFAULT_CHARSET,
    DEFAULT_PITCH, DT_LEFT, DT_NOPREFIX, DT_TOP, DT_WORDBREAK, DeleteDC, DeleteObject, DrawTextW,
    FW_BOLD, FW_SEMIBOLD, OUT_TT_PRECIS, SelectObject, SetBkMode, SetTextColor, TRANSPARENT,
};
use windows::core::PCWSTR;

use super::capture::RectI;

/// Active interactive tool inside the capture overlay.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ToolKind {
    Select,
    Rect,
    Ellipse,
    Line,
    Arrow,
    Pen,
    Highlighter,
    Mosaic,
    Text,
    Step,
}

impl ToolKind {
    pub const fn is_drawing(self) -> bool {
        !matches!(self, Self::Select)
    }
}

/// Redaction style for the Mosaic tool.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MosaicStyle {
    Pixelate,
    Blur,
}

/// Stroke thickness preset (scales line width, font size, and step badge radius).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StrokeSize {
    Small,
    Medium,
    Large,
}

impl StrokeSize {
    pub const fn stroke_width(self) -> f32 {
        match self {
            Self::Small => 2.5,
            Self::Medium => 4.5,
            Self::Large => 7.5,
        }
    }

    pub const fn highlighter_width(self) -> f32 {
        match self {
            Self::Small => 14.0,
            Self::Medium => 22.0,
            Self::Large => 34.0,
        }
    }

    pub const fn mosaic_brush_radius(self) -> i32 {
        match self {
            Self::Small => 12,
            Self::Medium => 20,
            Self::Large => 32,
        }
    }

    pub const fn mosaic_block(self) -> i32 {
        match self {
            Self::Small => 8,
            Self::Medium => 12,
            Self::Large => 18,
        }
    }

    pub const fn font_px(self) -> i32 {
        match self {
            Self::Small => 18,
            Self::Medium => 24,
            Self::Large => 32,
        }
    }

    pub const fn step_radius(self) -> f32 {
        match self {
            Self::Small => 12.0,
            Self::Medium => 15.0,
            Self::Large => 19.0,
        }
    }
}

/// RGB swatch color.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Rgb {
    pub r: u8,
    pub g: u8,
    pub b: u8,
}

impl Rgb {
    pub const fn new(r: u8, g: u8, b: u8) -> Self {
        Self { r, g, b }
    }

    /// Swaps R and B so `tiny-skia` blends directly onto an opaque BGRA32 DIB buffer.
    pub fn to_bgra_skia(self, alpha: u8) -> Color {
        Color::from_rgba8(self.b, self.g, self.r, alpha)
    }
}

pub const PALETTE: [Rgb; 8] = [
    Rgb::new(239, 68, 68),   // Red
    Rgb::new(249, 115, 22),  // Orange
    Rgb::new(250, 204, 21),  // Yellow
    Rgb::new(34, 197, 94),   // Green
    Rgb::new(56, 189, 248),  // Sky / Cyan
    Rgb::new(139, 92, 246),  // Violet
    Rgb::new(255, 255, 255), // White
    Rgb::new(17, 24, 39),    // Ink
];

/// A single undoable annotation item in virtual-desktop coordinates.
#[derive(Debug, Clone)]
pub enum Annotation {
    Rect {
        x0: f32,
        y0: f32,
        x1: f32,
        y1: f32,
        color: Rgb,
        width: f32,
    },
    Ellipse {
        x0: f32,
        y0: f32,
        x1: f32,
        y1: f32,
        color: Rgb,
        width: f32,
    },
    Line {
        x0: f32,
        y0: f32,
        x1: f32,
        y1: f32,
        color: Rgb,
        width: f32,
    },
    Arrow {
        x0: f32,
        y0: f32,
        x1: f32,
        y1: f32,
        color: Rgb,
        width: f32,
    },
    Pen {
        points: Vec<(f32, f32)>,
        color: Rgb,
        width: f32,
    },
    Highlighter {
        points: Vec<(f32, f32)>,
        color: Rgb,
        width: f32,
    },
    Mosaic {
        points: Vec<(f32, f32)>,
        radius: i32,
        block: i32,
        style: MosaicStyle,
    },
    Text {
        x: f32,
        y: f32,
        text: String,
        color: Rgb,
        font_px: i32,
    },
    Step {
        x: f32,
        y: f32,
        number: u32,
        color: Rgb,
        radius: f32,
    },
}

/// Snaps `(x1, y1)` relative to `(x0, y0)` to the nearest 45-degree angle when Shift is held.
pub fn snap_45(x0: f32, y0: f32, x1: f32, y1: f32) -> (f32, f32) {
    let dx = x1 - x0;
    let dy = y1 - y0;
    let dist = (dx * dx + dy * dy).sqrt();
    if dist < 1.0 {
        return (x1, y1);
    }
    let angle = dy.atan2(dx);
    let step = std::f32::consts::FRAC_PI_4;
    let snapped = (angle / step).round() * step;
    (x0 + dist * snapped.cos(), y0 + dist * snapped.sin())
}

/// Snaps `(x1, y1)` to a square/circle relative to `(x0, y0)` when Shift is held.
pub fn snap_square(x0: f32, y0: f32, x1: f32, y1: f32) -> (f32, f32) {
    let dx = x1 - x0;
    let dy = y1 - y0;
    let side = dx.abs().max(dy.abs());
    (x0 + side.copysign(dx), y0 + side.copysign(dy))
}

/// Renders all `annotations` directly onto an opaque top-down BGRA32 buffer.
///
/// `origin_x`/`origin_y` map virtual-desktop coordinates into buffer-local coordinates.
/// If `clip` is provided, drawing is clipped to that buffer-local rectangle.
pub fn render_annotations(
    bgra: &mut [u8],
    width: i32,
    height: i32,
    origin_x: f32,
    origin_y: f32,
    annotations: &[Annotation],
    clip: Option<RectI>,
) {
    if width <= 0 || height <= 0 || annotations.is_empty() {
        return;
    }
    let clip_rect = clip
        .unwrap_or(RectI::new(0, 0, width, height))
        .clamp(width, height);
    if clip_rect.is_empty() {
        return;
    }

    let mask = if clip_rect != RectI::new(0, 0, width, height) {
        let mut m = Mask::new(width as u32, height as u32);
        if let Some(ref mut mask) = m
            && let Some(r) = Rect::from_ltrb(
                clip_rect.left as f32,
                clip_rect.top as f32,
                clip_rect.right as f32,
                clip_rect.bottom as f32,
            )
        {
            let path = PathBuilder::from_rect(r);
            mask.fill_path(&path, FillRule::Winding, false, Transform::identity());
        }
        m
    } else {
        None
    };

    for ann in annotations {
        match ann {
            Annotation::Mosaic {
                points,
                radius,
                block,
                style,
            } => {
                apply_mosaic(
                    bgra, width, height, origin_x, origin_y, points, *radius, *block, *style,
                    clip_rect,
                );
            }
            Annotation::Text {
                x,
                y,
                text,
                color,
                font_px,
            } => {
                draw_gdi_text(
                    bgra,
                    width,
                    height,
                    (*x - origin_x).round() as i32,
                    (*y - origin_y).round() as i32,
                    text,
                    *color,
                    *font_px,
                    clip_rect,
                );
            }
            Annotation::Step {
                x,
                y,
                number,
                color,
                radius,
            } => {
                let cx = *x - origin_x;
                let cy = *y - origin_y;
                if let Some(mut pixmap) = PixmapMut::from_bytes(bgra, width as u32, height as u32) {
                    draw_step_badge(&mut pixmap, cx, cy, *radius, *color, mask.as_ref());
                }
                let text = number.to_string();
                let font_px = (*radius * 1.25).round() as i32;
                let text_color = if is_light(*color) {
                    Rgb::new(17, 24, 39)
                } else {
                    Rgb::new(255, 255, 255)
                };
                draw_centered_badge_text(
                    bgra,
                    width,
                    height,
                    cx.round() as i32,
                    cy.round() as i32,
                    &text,
                    text_color,
                    font_px,
                    clip_rect,
                );
            }
            _ => {
                if let Some(mut pixmap) = PixmapMut::from_bytes(bgra, width as u32, height as u32) {
                    draw_vector_annotation(&mut pixmap, origin_x, origin_y, ann, mask.as_ref());
                }
            }
        }
    }
}

fn is_light(c: Rgb) -> bool {
    let lum = 0.299 * c.r as f32 + 0.587 * c.g as f32 + 0.114 * c.b as f32;
    lum > 180.0
}

fn draw_vector_annotation(
    pixmap: &mut PixmapMut<'_>,
    ox: f32,
    oy: f32,
    ann: &Annotation,
    mask: Option<&Mask>,
) {
    match ann {
        Annotation::Rect {
            x0,
            y0,
            x1,
            y1,
            color,
            width,
        } => {
            let l = x0.min(*x1) - ox;
            let t = y0.min(*y1) - oy;
            let r = x0.max(*x1) - ox;
            let b = y0.max(*y1) - oy;
            let Some(rect) = Rect::from_ltrb(l, t, r, b) else {
                return;
            };
            let path = PathBuilder::from_rect(rect);
            let mut paint = Paint::default();
            paint.set_color(color.to_bgra_skia(255));
            paint.anti_alias = true;
            let stroke = Stroke {
                width: *width,
                line_join: LineJoin::Round,
                line_cap: LineCap::Round,
                ..Default::default()
            };
            pixmap.stroke_path(&path, &paint, &stroke, Transform::identity(), mask);
        }
        Annotation::Ellipse {
            x0,
            y0,
            x1,
            y1,
            color,
            width,
        } => {
            let l = x0.min(*x1) - ox;
            let t = y0.min(*y1) - oy;
            let r = x0.max(*x1) - ox;
            let b = y0.max(*y1) - oy;
            let Some(rect) = Rect::from_ltrb(l, t, r, b) else {
                return;
            };
            let Some(path) = PathBuilder::from_oval(rect) else {
                return;
            };
            let mut paint = Paint::default();
            paint.set_color(color.to_bgra_skia(255));
            paint.anti_alias = true;
            let stroke = Stroke {
                width: *width,
                ..Default::default()
            };
            pixmap.stroke_path(&path, &paint, &stroke, Transform::identity(), mask);
        }
        Annotation::Line {
            x0,
            y0,
            x1,
            y1,
            color,
            width,
        } => {
            let mut pb = PathBuilder::new();
            pb.move_to(*x0 - ox, *y0 - oy);
            pb.line_to(*x1 - ox, *y1 - oy);
            let Some(path) = pb.finish() else { return };
            let mut paint = Paint::default();
            paint.set_color(color.to_bgra_skia(255));
            paint.anti_alias = true;
            let stroke = Stroke {
                width: *width,
                line_cap: LineCap::Round,
                ..Default::default()
            };
            pixmap.stroke_path(&path, &paint, &stroke, Transform::identity(), mask);
        }
        Annotation::Arrow {
            x0,
            y0,
            x1,
            y1,
            color,
            width,
        } => {
            let sx = *x0 - ox;
            let sy = *y0 - oy;
            let ex = *x1 - ox;
            let ey = *y1 - oy;
            let dx = ex - sx;
            let dy = ey - sy;
            let len = (dx * dx + dy * dy).sqrt();
            if len < 2.0 {
                return;
            }
            let ux = dx / len;
            let uy = dy / len;
            let px = -uy;
            let py = ux;

            let head_len = (width * 4.2).max(14.0).min(len * 0.55);
            let head_half_w = head_len * 0.48;
            let neck_half_w = (width * 0.65).max(1.5);
            let tail_half_w = (width * 0.28).max(0.8);

            let base_x = ex - ux * head_len;
            let base_y = ey - uy * head_len;
            let notch_x = ex - ux * (head_len * 0.82);
            let notch_y = ey - uy * (head_len * 0.82);

            let mut pb = PathBuilder::new();
            pb.move_to(sx + px * tail_half_w, sy + py * tail_half_w);
            pb.line_to(notch_x + px * neck_half_w, notch_y + py * neck_half_w);
            pb.line_to(base_x + px * head_half_w, base_y + py * head_half_w);
            pb.line_to(ex, ey);
            pb.line_to(base_x - px * head_half_w, base_y - py * head_half_w);
            pb.line_to(notch_x - px * neck_half_w, notch_y - py * neck_half_w);
            pb.line_to(sx - px * tail_half_w, sy - py * tail_half_w);
            pb.close();

            let Some(path) = pb.finish() else { return };
            let mut paint = Paint::default();
            paint.set_color(color.to_bgra_skia(255));
            paint.anti_alias = true;
            pixmap.fill_path(&path, &paint, FillRule::Winding, Transform::identity(), mask);
        }
        Annotation::Pen {
            points,
            color,
            width,
        } => {
            draw_polyline(pixmap, ox, oy, points, *color, 255, *width, mask);
        }
        Annotation::Highlighter {
            points,
            color,
            width,
        } => {
            draw_polyline(pixmap, ox, oy, points, *color, 102, *width, mask);
        }
        _ => {}
    }
}

fn draw_polyline(
    pixmap: &mut PixmapMut<'_>,
    ox: f32,
    oy: f32,
    points: &[(f32, f32)],
    color: Rgb,
    alpha: u8,
    width: f32,
    mask: Option<&Mask>,
) {
    if points.is_empty() {
        return;
    }
    let mut paint = Paint::default();
    paint.set_color(color.to_bgra_skia(alpha));
    paint.anti_alias = true;

    if points.len() == 1 {
        let (x, y) = points[0];
        if let Some(path) = PathBuilder::from_circle(x - ox, y - oy, width * 0.5) {
            pixmap.fill_path(&path, &paint, FillRule::Winding, Transform::identity(), mask);
        }
        return;
    }

    let mut pb = PathBuilder::new();
    pb.move_to(points[0].0 - ox, points[0].1 - oy);
    for window in points.windows(2) {
        let mid_x = (window[0].0 + window[1].0) * 0.5 - ox;
        let mid_y = (window[0].1 + window[1].1) * 0.5 - oy;
        pb.quad_to(window[0].0 - ox, window[0].1 - oy, mid_x, mid_y);
    }
    if let Some(&(lx, ly)) = points.last() {
        pb.line_to(lx - ox, ly - oy);
    }
    let Some(path) = pb.finish() else { return };
    let stroke = Stroke {
        width,
        line_cap: LineCap::Round,
        line_join: LineJoin::Round,
        ..Default::default()
    };
    pixmap.stroke_path(&path, &paint, &stroke, Transform::identity(), mask);
}

fn draw_step_badge(
    pixmap: &mut PixmapMut<'_>,
    cx: f32,
    cy: f32,
    radius: f32,
    color: Rgb,
    mask: Option<&Mask>,
) {
    // Subtle dark outer halo for contrast on bright backgrounds.
    if let Some(halo) = PathBuilder::from_circle(cx, cy, radius + 1.8) {
        let mut paint = Paint::default();
        paint.set_color(Rgb::new(0, 0, 0).to_bgra_skia(90));
        paint.anti_alias = true;
        pixmap.fill_path(&halo, &paint, FillRule::Winding, Transform::identity(), mask);
    }
    // Crisp white ring.
    if let Some(ring) = PathBuilder::from_circle(cx, cy, radius + 1.0) {
        let mut paint = Paint::default();
        paint.set_color(Rgb::new(255, 255, 255).to_bgra_skia(245));
        paint.anti_alias = true;
        pixmap.fill_path(&ring, &paint, FillRule::Winding, Transform::identity(), mask);
    }
    // Filled badge disc.
    if let Some(disc) = PathBuilder::from_circle(cx, cy, radius - 0.8) {
        let mut paint = Paint::default();
        paint.set_color(color.to_bgra_skia(255));
        paint.anti_alias = true;
        pixmap.fill_path(&disc, &paint, FillRule::Winding, Transform::identity(), mask);
    }
}

#[allow(clippy::too_many_arguments)]
fn apply_mosaic(
    bgra: &mut [u8],
    width: i32,
    height: i32,
    ox: f32,
    oy: f32,
    points: &[(f32, f32)],
    radius: i32,
    block: i32,
    style: MosaicStyle,
    clip: RectI,
) {
    if points.is_empty() || radius <= 0 {
        return;
    }
    let block = block.max(4);
    let mut min_x = i32::MAX;
    let mut min_y = i32::MAX;
    let mut max_x = i32::MIN;
    let mut max_y = i32::MIN;
    for &(px, py) in points {
        let lx = (px - ox).round() as i32;
        let ly = (py - oy).round() as i32;
        min_x = min_x.min(lx - radius);
        min_y = min_y.min(ly - radius);
        max_x = max_x.max(lx + radius);
        max_y = max_y.max(ly + radius);
    }
    let bounds = RectI::new(min_x, min_y, max_x + 1, max_y + 1);
    let roi = RectI::new(
        bounds.left.max(clip.left),
        bounds.top.max(clip.top),
        bounds.right.min(clip.right),
        bounds.bottom.min(clip.bottom),
    );
    if roi.is_empty() {
        return;
    }

    let rw = roi.width() as usize;
    let rh = roi.height() as usize;
    let mut hit = vec![false; rw * rh];
    let r2 = (radius * radius) as f32;

    // Rasterize brush segments into `hit` mask.
    let mut prev: Option<(f32, f32)> = None;
    for &(px, py) in points {
        let cur = (px - ox, py - oy);
        let (x0, y0) = prev.unwrap_or(cur);
        let (x1, y1) = cur;
        let dx = x1 - x0;
        let dy = y1 - y0;
        let steps = ((dx * dx + dy * dy).sqrt() / (radius as f32 * 0.35).max(1.0)).ceil() as i32;
        let steps = steps.max(1);
        for s in 0..=steps {
            let t = s as f32 / steps as f32;
            let cx = x0 + dx * t;
            let cy = y0 + dy * t;
            let sx0 = ((cx as i32) - radius).max(roi.left);
            let sx1 = ((cx as i32) + radius).min(roi.right - 1);
            let sy0 = ((cy as i32) - radius).max(roi.top);
            let sy1 = ((cy as i32) + radius).min(roi.bottom - 1);
            for y in sy0..=sy1 {
                let fy = y as f32 - cy;
                let row_off = (y - roi.top) as usize * rw;
                for x in sx0..=sx1 {
                    let fx = x as f32 - cx;
                    if fx * fx + fy * fy <= r2 {
                        hit[row_off + (x - roi.left) as usize] = true;
                    }
                }
            }
        }
        prev = Some(cur);
    }

    let stride = width as usize * 4;
    match style {
        MosaicStyle::Pixelate => {
            // Compute block averages aligned to global coordinates so adjacent strokes join cleanly.
            let bx0 = (roi.left / block) * block;
            let by0 = (roi.top / block) * block;
            let mut by = by0;
            while by < roi.bottom {
                let mut bx = bx0;
                while bx < roi.right {
                    let x0 = bx.max(0);
                    let y0 = by.max(0);
                    let x1 = (bx + block).min(width);
                    let y1 = (by + block).min(height);
                    let mut sum_b = 0u64;
                    let mut sum_g = 0u64;
                    let mut sum_r = 0u64;
                    let mut count = 0u64;
                    for y in y0..y1 {
                        let row_off = y as usize * stride;
                        for x in x0..x1 {
                            let idx = row_off + x as usize * 4;
                            sum_b += u64::from(bgra[idx]);
                            sum_g += u64::from(bgra[idx + 1]);
                            sum_r += u64::from(bgra[idx + 2]);
                            count += 1;
                        }
                    }
                    if count > 0 {
                        let avg = [
                            (sum_b / count) as u8,
                            (sum_g / count) as u8,
                            (sum_r / count) as u8,
                            255,
                        ];
                        let py0 = y0.max(roi.top);
                        let py1 = y1.min(roi.bottom);
                        let px0 = x0.max(roi.left);
                        let px1 = x1.min(roi.right);
                        for y in py0..py1 {
                            let hit_row = (y - roi.top) as usize * rw;
                            let dst_row = y as usize * stride;
                            for x in px0..px1 {
                                if hit[hit_row + (x - roi.left) as usize] {
                                    let idx = dst_row + x as usize * 4;
                                    bgra[idx..idx + 4].copy_from_slice(&avg);
                                }
                            }
                        }
                    }
                    bx += block;
                }
                by += block;
            }
        }
        MosaicStyle::Blur => {
            // Fast 2-pass separable box blur over ROI, then write masked pixels back.
            let r = (block / 2).max(4);
            let mut temp = vec![0u8; rw * rh * 4];
            let mut blurred = vec![0u8; rw * rh * 4];
            for y in 0..rh {
                let src_row = (roi.top as usize + y) * stride;
                for x in 0..rw {
                    let mut sb = 0u32;
                    let mut sg = 0u32;
                    let mut sr = 0u32;
                    let mut cnt = 0u32;
                    let gx = roi.left + x as i32;
                    for k in -r..=r {
                        let sx = (gx + k).clamp(0, width - 1) as usize;
                        let idx = src_row + sx * 4;
                        sb += u32::from(bgra[idx]);
                        sg += u32::from(bgra[idx + 1]);
                        sr += u32::from(bgra[idx + 2]);
                        cnt += 1;
                    }
                    let d = (y * rw + x) * 4;
                    temp[d] = (sb / cnt) as u8;
                    temp[d + 1] = (sg / cnt) as u8;
                    temp[d + 2] = (sr / cnt) as u8;
                    temp[d + 3] = 255;
                }
            }
            for y in 0..rh {
                for x in 0..rw {
                    let mut sb = 0u32;
                    let mut sg = 0u32;
                    let mut sr = 0u32;
                    let mut cnt = 0u32;
                    for k in -r..=r {
                        let sy = (y as i32 + k).clamp(0, rh as i32 - 1) as usize;
                        let s = (sy * rw + x) * 4;
                        sb += u32::from(temp[s]);
                        sg += u32::from(temp[s + 1]);
                        sr += u32::from(temp[s + 2]);
                        cnt += 1;
                    }
                    let d = (y * rw + x) * 4;
                    blurred[d] = (sb / cnt) as u8;
                    blurred[d + 1] = (sg / cnt) as u8;
                    blurred[d + 2] = (sr / cnt) as u8;
                    blurred[d + 3] = 255;
                }
            }
            for y in 0..rh {
                let dst_row = (roi.top as usize + y) * stride;
                for x in 0..rw {
                    if hit[y * rw + x] {
                        let s = (y * rw + x) * 4;
                        let d = dst_row + (roi.left as usize + x) * 4;
                        bgra[d..d + 4].copy_from_slice(&blurred[s..s + 4]);
                    }
                }
            }
        }
    }
}

/// Renders crisp Unicode/CJK text via GDI into a scratch alpha mask and blends it onto `bgra`
/// with a subtle contrast shadow so text remains legible on both light and dark surfaces.
#[allow(clippy::too_many_arguments)]
pub fn draw_gdi_text(
    bgra: &mut [u8],
    buf_w: i32,
    buf_h: i32,
    x: i32,
    y: i32,
    text: &str,
    color: Rgb,
    font_px: i32,
    clip: RectI,
) {
    if text.trim().is_empty() || buf_w <= 0 || buf_h <= 0 {
        return;
    }
    let max_w = (clip.right - x).min(buf_w).max(40);
    let max_h = (clip.bottom - y).min(buf_h).max(font_px + 8);
    let Some((tw, th, alpha_mask)) = rasterize_text_alpha(text, font_px, max_w, max_h, false) else {
        return;
    };

    let shadow = if is_light(color) {
        Rgb::new(0, 0, 0)
    } else {
        Rgb::new(255, 255, 255)
    };
    blend_alpha_mask(bgra, buf_w, buf_h, x + 1, y + 1, tw, th, &alpha_mask, shadow, 140, clip);
    blend_alpha_mask(bgra, buf_w, buf_h, x, y, tw, th, &alpha_mask, color, 255, clip);
}

#[allow(clippy::too_many_arguments)]
fn draw_centered_badge_text(
    bgra: &mut [u8],
    buf_w: i32,
    buf_h: i32,
    cx: i32,
    cy: i32,
    text: &str,
    color: Rgb,
    font_px: i32,
    clip: RectI,
) {
    let Some((tw, th, alpha_mask)) = rasterize_text_alpha(text, font_px, 80, 60, true) else {
        return;
    };
    // Find tight non-zero alpha bounding box so the numeral centers optically inside the circle.
    let mut min_x = tw;
    let mut min_y = th;
    let mut max_x = 0;
    let mut max_y = 0;
    for y in 0..th {
        for x in 0..tw {
            if alpha_mask[(y * tw + x) as usize] > 16 {
                min_x = min_x.min(x);
                min_y = min_y.min(y);
                max_x = max_x.max(x);
                max_y = max_y.max(y);
            }
        }
    }
    if min_x > max_x || min_y > max_y {
        return;
    }
    let glyph_cx = (min_x + max_x + 1) / 2;
    let glyph_cy = (min_y + max_y + 1) / 2;
    let ox = cx - glyph_cx;
    let oy = cy - glyph_cy;
    blend_alpha_mask(bgra, buf_w, buf_h, ox, oy, tw, th, &alpha_mask, color, 255, clip);
}

/// Renders white text on a black GDI DIB and returns its grayscale luminance as an alpha mask.
fn rasterize_text_alpha(
    text: &str,
    font_px: i32,
    max_w: i32,
    max_h: i32,
    bold: bool,
) -> Option<(i32, i32, Vec<u8>)> {
    let w = max_w.clamp(16, 2048);
    let h = max_h.clamp(16, 2048);
    let mut wide: Vec<u16> = text.encode_utf16().collect();
    if wide.is_empty() {
        return None;
    }

    unsafe {
        let dc = CreateCompatibleDC(None);
        if dc.is_invalid() {
            return None;
        }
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
        let Ok(bmp) = CreateDIBSection(Some(dc), &bmi, DIB_RGB_COLORS, &mut bits, None, 0) else {
            let _ = DeleteDC(dc);
            return None;
        };
        if bmp.is_invalid() || bits.is_null() {
            let _ = DeleteDC(dc);
            return None;
        }
        let prev_bmp = SelectObject(dc, bmp.into());
        let face: Vec<u16> = "Microsoft YaHei UI\0".encode_utf16().collect();
        let font = CreateFontW(
            -font_px,
            0,
            0,
            0,
            if bold { FW_BOLD.0 } else { FW_SEMIBOLD.0 } as i32,
            0,
            0,
            0,
            DEFAULT_CHARSET,
            OUT_TT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY,
            DEFAULT_PITCH.0 as u32,
            PCWSTR(face.as_ptr()),
        );
        let prev_font = SelectObject(dc, font.into());
        let _ = SetBkMode(dc, TRANSPARENT);
        let _ = SetTextColor(dc, windows::Win32::Foundation::COLORREF(0x00FF_FFFF));

        let mut rc = RECT {
            left: 0,
            top: 0,
            right: w,
            bottom: h,
        };
        let _ = DrawTextW(dc, &mut wide, &mut rc, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);

        let pixels = std::slice::from_raw_parts(bits as *const u8, (w * h * 4) as usize);
        let mut alpha = vec![0u8; (w * h) as usize];
        for (i, px) in pixels.chunks_exact(4).enumerate() {
            // Maximum channel of white-on-black antialiased text is exact coverage.
            alpha[i] = px[0].max(px[1]).max(px[2]);
        }

        let _ = SelectObject(dc, prev_font);
        let _ = DeleteObject(font.into());
        let _ = SelectObject(dc, prev_bmp);
        let _ = DeleteObject(bmp.into());
        let _ = DeleteDC(dc);

        Some((w, h, alpha))
    }
}

#[allow(clippy::too_many_arguments)]
fn blend_alpha_mask(
    bgra: &mut [u8],
    buf_w: i32,
    buf_h: i32,
    ox: i32,
    oy: i32,
    mw: i32,
    mh: i32,
    mask: &[u8],
    color: Rgb,
    opacity: u8,
    clip: RectI,
) {
    let stride = buf_w as usize * 4;
    let x0 = ox.max(clip.left).max(0);
    let y0 = oy.max(clip.top).max(0);
    let x1 = (ox + mw).min(clip.right).min(buf_w);
    let y1 = (oy + mh).min(clip.bottom).min(buf_h);
    if x0 >= x1 || y0 >= y1 {
        return;
    }
    let op = u32::from(opacity);
    for y in y0..y1 {
        let my = (y - oy) as usize * mw as usize;
        let dst_row = y as usize * stride;
        for x in x0..x1 {
            let m = u32::from(mask[my + (x - ox) as usize]);
            if m == 0 {
                continue;
            }
            let a = (m * op + 127) / 255;
            let inv = 255 - a;
            let idx = dst_row + x as usize * 4;
            bgra[idx] = ((u32::from(color.b) * a + u32::from(bgra[idx]) * inv + 127) / 255) as u8;
            bgra[idx + 1] =
                ((u32::from(color.g) * a + u32::from(bgra[idx + 1]) * inv + 127) / 255) as u8;
            bgra[idx + 2] =
                ((u32::from(color.r) * a + u32::from(bgra[idx + 2]) * inv + 127) / 255) as u8;
            bgra[idx + 3] = 255;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn snap_45_locks_to_cardinal_and_diagonal() {
        let (x, y) = snap_45(0.0, 0.0, 100.0, 8.0);
        assert!((x - 100.32).abs() < 1.0);
        assert!(y.abs() < 0.01);

        let (dx, dy) = snap_45(0.0, 0.0, 100.0, 95.0);
        assert!((dx - dy).abs() < 0.01);
    }

    #[test]
    fn render_vector_and_mosaic_keeps_opaque_bgra() {
        let mut buf = vec![0u8; 64 * 64 * 4];
        for px in buf.chunks_exact_mut(4) {
            px.copy_from_slice(&[30, 40, 50, 255]);
        }
        let anns = vec![
            Annotation::Rect {
                x0: 10.0,
                y0: 10.0,
                x1: 50.0,
                y1: 50.0,
                color: PALETTE[0],
                width: 4.0,
            },
            Annotation::Arrow {
                x0: 12.0,
                y0: 12.0,
                x1: 48.0,
                y1: 48.0,
                color: PALETTE[3],
                width: 4.0,
            },
            Annotation::Mosaic {
                points: vec![(32.0, 32.0)],
                radius: 8,
                block: 6,
                style: MosaicStyle::Pixelate,
            },
        ];
        render_annotations(&mut buf, 64, 64, 0.0, 0.0, &anns, None);
        // Verify red channel was painted on top border of rectangle (y=10, x=30)
        let idx = (10 * 64 + 30) * 4;
        assert!(buf[idx + 2] > 180, "expected red channel painted on rect border");
        assert_eq!(buf[idx + 3], 255);
    }

    #[test]
    fn short_arrows_and_tiny_text_crops_never_panic() {
        let mut buf = vec![128u8; 24 * 24 * 4];
        let anns = vec![
            // Very short arrows that previously tripped f32::clamp(14.0, len * 0.45)
            Annotation::Arrow {
                x0: 10.0,
                y0: 10.0,
                x1: 12.5,
                y1: 10.0,
                color: PALETTE[0],
                width: 4.0,
            },
            Annotation::Arrow {
                x0: 4.0,
                y0: 4.0,
                x1: 14.0,
                y1: 14.0,
                color: PALETTE[1],
                width: 7.0,
            },
            Annotation::Text {
                x: 2.0,
                y: 2.0,
                text: "A".into(),
                color: PALETTE[2],
                font_px: 28,
            },
            Annotation::Step {
                x: 12.0,
                y: 12.0,
                number: 1,
                color: PALETTE[0],
                radius: 14.0,
            },
        ];
        render_annotations(&mut buf, 24, 24, 0.0, 0.0, &anns, None);
    }
}
