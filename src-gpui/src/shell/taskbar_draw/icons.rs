//! Crisp anti-aliased monochrome vector icons for taskbar monitor readings
//! (wireless headset, mouse, keyboard, gamepad, microphone, speaker, phone,
//! and generic wireless battery). Rendered into an 8-bit coverage `Mask` via
//! `tiny-skia` so icons inherit the exact theme tint, shade, opacity, and
//! hover effects of taskbar text runs.

use super::masks::Mask;
use super::{CellIcon, Fonts, Painter, Run};
use tiny_skia::{FillRule, LineCap, LineJoin, Paint, PathBuilder, Pixmap, Stroke, Transform};
use windows::Win32::Foundation::RECT;

fn add_rounded_rect(pb: &mut PathBuilder, x: f32, y: f32, w: f32, h: f32, r: f32) {
    let r = r.min(w * 0.5).min(h * 0.5).max(0.);
    let k = r * 0.552_284_8;
    let x1 = x + w;
    let y1 = y + h;
    pb.move_to(x + r, y);
    pb.line_to(x1 - r, y);
    if r > 0. {
        pb.cubic_to(x1 - r + k, y, x1, y + r - k, x1, y + r);
    }
    pb.line_to(x1, y1 - r);
    if r > 0. {
        pb.cubic_to(x1, y1 - r + k, x1 - r + k, y1, x1 - r, y1);
    }
    pb.line_to(x + r, y1);
    if r > 0. {
        pb.cubic_to(x + r - k, y1, x, y1 - r + k, x, y1 - r);
    }
    pb.line_to(x, y + r);
    if r > 0. {
        pb.cubic_to(x, y + r - k, x + r - k, y, x + r, y);
    }
    pb.close();
}

fn add_circle(pb: &mut PathBuilder, cx: f32, cy: f32, r: f32) {
    let k = r * 0.552_284_8;
    pb.move_to(cx, cy - r);
    pb.cubic_to(cx + k, cy - r, cx + r, cy - k, cx + r, cy);
    pb.cubic_to(cx + r, cy + k, cx + k, cy + r, cx, cy + r);
    pb.cubic_to(cx - k, cy + r, cx - r, cy + k, cx - r, cy);
    pb.cubic_to(cx - r, cy - k, cx - k, cy - r, cx, cy - r);
    pb.close();
}

fn fill_path(pixmap: &mut Pixmap, pb: PathBuilder, tf: Transform) {
    let Some(path) = pb.finish() else { return };
    let mut paint = Paint::default();
    paint.set_color_rgba8(255, 255, 255, 255);
    paint.anti_alias = true;
    pixmap.fill_path(&path, &paint, FillRule::Winding, tf, None);
}

fn stroke_path(pixmap: &mut Pixmap, pb: PathBuilder, width: f32, tf: Transform) {
    let Some(path) = pb.finish() else { return };
    let mut paint = Paint::default();
    paint.set_color_rgba8(255, 255, 255, 255);
    paint.anti_alias = true;
    let stroke = Stroke {
        width,
        line_cap: LineCap::Round,
        line_join: LineJoin::Round,
        ..Stroke::default()
    };
    pixmap.stroke_path(&path, &paint, &stroke, tf, None);
}

fn draw_icon(pixmap: &mut Pixmap, icon: CellIcon, scale: f32, width_units: f32) {
    let tf = Transform::from_scale(scale, scale);
    match icon {
        CellIcon::Headset => {
            // Arching headband from left earcup to right earcup.
            let mut band = PathBuilder::new();
            band.move_to(2.6, 8.6);
            band.cubic_to(2.6, 2.6, 13.4, 2.6, 13.4, 8.6);
            stroke_path(pixmap, band, 1.5, tf);

            // Solid rounded left & right earcups.
            let mut cups = PathBuilder::new();
            add_rounded_rect(&mut cups, 1.4, 7.6, 2.9, 5.2, 1.2);
            add_rounded_rect(&mut cups, 11.7, 7.6, 2.9, 5.2, 1.2);
            fill_path(pixmap, cups, tf);

            // Subtle mic boom curving from right earcup toward chin.
            let mut mic = PathBuilder::new();
            mic.move_to(12.8, 12.6);
            mic.quad_to(12.2, 14.7, 9.3, 14.7);
            stroke_path(pixmap, mic, 1.25, tf);
        }
        CellIcon::Mouse => {
            // Rounded gaming mouse body outline.
            let mut body = PathBuilder::new();
            add_rounded_rect(&mut body, 3.6, 1.4, 8.8, 13.2, 4.4);
            stroke_path(pixmap, body, 1.45, tf);

            // Center button seam down to the scroll wheel.
            let mut seam = PathBuilder::new();
            seam.move_to(8.0, 1.8);
            seam.line_to(8.0, 4.1);
            stroke_path(pixmap, seam, 1.1, tf);

            // Solid scroll wheel capsule.
            let mut wheel = PathBuilder::new();
            add_rounded_rect(&mut wheel, 7.1, 4.1, 1.8, 3.3, 0.9);
            fill_path(pixmap, wheel, tf);
        }
        CellIcon::Keyboard => {
            let mut frame = PathBuilder::new();
            add_rounded_rect(&mut frame, 1.2, 3.6, 13.6, 9.0, 1.8);
            stroke_path(pixmap, frame, 1.35, tf);

            let mut keys = PathBuilder::new();
            for row_y in [5.6, 7.8] {
                for col_x in [3.1, 5.4, 7.7, 10.0, 11.8] {
                    add_rounded_rect(&mut keys, col_x, row_y, 1.3, 1.3, 0.35);
                }
            }
            // Spacebar.
            add_rounded_rect(&mut keys, 4.6, 10.1, 6.8, 1.2, 0.5);
            fill_path(pixmap, keys, tf);
        }
        CellIcon::Gamepad => {
            let mut shell = PathBuilder::new();
            shell.move_to(4.2, 4.6);
            shell.line_to(11.8, 4.6);
            shell.cubic_to(13.8, 4.6, 14.8, 6.6, 14.5, 10.8);
            shell.cubic_to(14.3, 12.6, 12.8, 13.1, 11.8, 11.7);
            shell.line_to(10.6, 10.2);
            shell.line_to(5.4, 10.2);
            shell.line_to(4.2, 11.7);
            shell.cubic_to(3.2, 13.1, 1.7, 12.6, 1.5, 10.8);
            shell.cubic_to(1.2, 6.6, 2.2, 4.6, 4.2, 4.6);
            shell.close();
            stroke_path(pixmap, shell, 1.35, tf);

            // D-pad on the left.
            let mut dpad = PathBuilder::new();
            dpad.move_to(4.8, 6.4);
            dpad.line_to(4.8, 8.8);
            dpad.move_to(3.6, 7.6);
            dpad.line_to(6.0, 7.6);
            stroke_path(pixmap, dpad, 1.15, tf);

            // Two action buttons on the right.
            let mut btns = PathBuilder::new();
            add_circle(&mut btns, 10.3, 8.1, 0.85);
            add_circle(&mut btns, 12.0, 6.9, 0.85);
            fill_path(pixmap, btns, tf);
        }
        CellIcon::Microphone => {
            // Mic capsule.
            let mut head = PathBuilder::new();
            add_rounded_rect(&mut head, 5.6, 1.6, 4.8, 7.4, 2.4);
            fill_path(pixmap, head, tf);

            // U-cradle and stand.
            let mut stand = PathBuilder::new();
            stand.move_to(3.4, 7.4);
            stand.cubic_to(3.4, 12.1, 12.6, 12.1, 12.6, 7.4);
            stand.move_to(8.0, 11.4);
            stand.line_to(8.0, 14.3);
            stand.move_to(5.4, 14.3);
            stand.line_to(10.6, 14.3);
            stroke_path(pixmap, stand, 1.35, tf);
        }
        CellIcon::Speaker => {
            let mut box_pb = PathBuilder::new();
            add_rounded_rect(&mut box_pb, 3.4, 1.6, 9.2, 12.8, 1.8);
            stroke_path(pixmap, box_pb, 1.35, tf);

            let mut tweeter = PathBuilder::new();
            add_circle(&mut tweeter, 8.0, 4.7, 1.1);
            fill_path(pixmap, tweeter, tf);

            let mut woofer = PathBuilder::new();
            add_circle(&mut woofer, 8.0, 10.0, 2.4);
            stroke_path(pixmap, woofer, 1.35, tf);
        }
        CellIcon::Phone => {
            let mut frame = PathBuilder::new();
            add_rounded_rect(&mut frame, 4.2, 1.4, 7.6, 13.2, 1.6);
            stroke_path(pixmap, frame, 1.35, tf);

            let mut bar = PathBuilder::new();
            bar.move_to(6.8, 12.4);
            bar.line_to(9.2, 12.4);
            stroke_path(pixmap, bar, 1.25, tf);
        }
        CellIcon::Peripheral => {
            // Horizontal battery body + terminal + charge bar.
            let mut body = PathBuilder::new();
            add_rounded_rect(&mut body, 1.4, 4.2, 11.4, 7.6, 1.6);
            stroke_path(pixmap, body, 1.35, tf);

            let mut detail = PathBuilder::new();
            add_rounded_rect(&mut detail, 13.4, 6.4, 1.4, 3.2, 0.5);
            add_rounded_rect(&mut detail, 3.3, 6.1, 3.2, 3.8, 0.6);
            fill_path(pixmap, detail, tf);
        }
        CellIcon::ChargingBolt => {
            // Sharp filled charging bolt centered horizontally inside the
            // narrow advance box and optically matched to digit cap height.
            let cx = width_units * 0.5;
            let mut bolt = PathBuilder::new();
            bolt.move_to(cx + 1.15, 1.4);
            bolt.line_to(cx - 3.65, 8.7);
            bolt.line_to(cx - 0.15, 8.7);
            bolt.line_to(cx - 1.15, 14.6);
            bolt.line_to(cx + 3.65, 7.3);
            bolt.line_to(cx + 0.15, 7.3);
            bolt.close();
            fill_path(pixmap, bolt, tf);
        }
    }
}

/// Rasterizes `icon` for `run` into `mask`, vertically centered against the
/// adjacent text's cap height.
pub(super) fn rasterize(painter: &Painter, run: &Run, icon: CellIcon, mask: &mut Mask) -> bool {
    let height = run.size.max(8) as u32;
    let width = icon.width(run.size).max(5) as u32;
    let Some(mut pixmap) = Pixmap::new(width, height) else {
        return false;
    };
    let scale = height as f32 / 16.0;
    draw_icon(&mut pixmap, icon, scale, width as f32 / scale);

    // Center vertically on the text's cap middle so the icon aligns with digits.
    let cap_mid = run.baseline as f32 - painter.cap(run.size) * 0.5;
    let top = (cap_mid - height as f32 * 0.5).round() as i32;
    let left = run.x;
    let rect = RECT {
        left,
        top,
        right: left + width as i32,
        bottom: top + height as i32,
    };
    let alpha: Vec<u8> = pixmap.pixels().iter().map(|p| p.alpha()).collect();
    mask.record(rect, &alpha, 1, painter.weights);
    true
}
