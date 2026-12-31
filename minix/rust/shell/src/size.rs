//! The screen: how large everything on it is, and after how long it goes dark.
//! The sign on the panel, the choice, and the keys.

use crate::{look, panel, Order, Shell};
use meecho_toolkit::{key, theme, Align, Icon, Rect, Scale, Style, Ui};

const WIDTH: i32 = 340;
const HEAD: i32 = 44;
/// What is left of a small screen must still hold the panel and a window.
const LEAST: (i32, i32) = (640, 480);

/// Whether there is room enough for anything on such a screen.
pub fn fits(scale: Scale, screen: (i32, i32)) -> bool {
    scale == Scale::Normal || scale.point(screen.0) >= LEAST.0 && scale.point(screen.1) >= LEAST.1
}

/// The largest that fits and is no larger than `scale`.
pub fn at_most(scale: Scale, screen: (i32, i32)) -> Scale {
    let fitting = Scale::ALL.into_iter().rev().filter(|s| *s as u8 <= scale as u8);
    fitting.into_iter().find(|s| fits(*s, screen)).unwrap_or_default()
}

/// Where a part of the shell, given in points of a screen that is `points`
/// large, is on the real one.  A pixel or two may be left over: they are
/// above and not below.
pub fn pixels(scale: Scale, r: Rect, points: (i32, i32), screen: (i32, i32)) -> Rect {
    let p = scale.rect(r);
    let w = if r.w == points.0 { screen.0 } else { scale.px(r.w).min(screen.0) };
    let h = scale.px(r.h).min(screen.1);
    let y = screen.1 - scale.px(points.1) + p.bottom() - h;
    Rect::new(p.x.min(screen.0 - w), y.max(0), w, h)
}

/// Seconds, 0: never.
const RESTS: [(u32, &str); 4] = [(300, "5 мин"), (600, "10 мин"), (1800, "30 мин"), (0, "Никогда")];
pub const REST: u32 = 600;

/// One of several: text, whether it is so now, whether it can be.  The one
/// that is chosen instead.
fn choice(ui: &mut Ui, name: &str, mut row: Rect, all: &[(String, bool, bool)]) -> Option<usize> {
    let mut chosen = None;
    ui.round(row, 9, look::warm(0.06));
    for (i, (text, now, can)) in all.iter().enumerate() {
        let cell = row.cut_left(row.w / (all.len() - i) as i32);
        let id = ui.id((name, i));
        let t = if *can { ui.touch(id, cell) } else { Default::default() };
        if *now {
            ui.round(cell.inset(3), 7, theme::solid(theme::ACCENT));
        } else if t.hot {
            ui.round(cell.inset(3), 7, look::warm(if t.held { 0.06 } else { 0.1 }));
        }
        let color = match () {
            _ if *now => theme::BACK,
            _ if *can => theme::TEXT,
            _ => theme::FAINT,
        };
        let style = if *now { Style::Bold } else { Style::Body };
        ui.label(cell, style, color, Align::Middle, text);
        if t.clicked && !now {
            chosen = Some(i);
        }
    }
    chosen
}

impl Shell {
    pub const SIZE: (i32, i32) = (WIDTH, HEAD + 1 + 198);

    /// One step up or down, as far as the screen allows.
    pub(crate) fn step_size(&mut self, up: bool) {
        let Some(at) = Scale::ALL.iter().position(|s| *s == self.scale) else { return };
        let to = if up { at + 1 } else { at.wrapping_sub(1) };
        if let Some(s) = Scale::ALL.get(to).filter(|s| fits(**s, self.screen)) {
            self.orders.push(Order::Scale(*s));
        }
    }

    pub fn size_ui(&mut self, ui: &mut Ui) {
        if ui.shortcut(key::ESCAPE, 0) {
            self.open = None;
            self.changed = true;
        }
        ui.set_ground(look::ground());
        let mut r = ui.area();
        let mut head = r.cut_top(HEAD);
        head.cut_left(16);
        head.cut_right(16);
        ui.label(head, Style::Bold, theme::STRONG, Align::Left, "Экран");
        let (w, h) = self.screen;
        ui.label(head, Style::Small, theme::QUIET, Align::Right, &format!("{w} × {h}"));
        ui.rule(r.cut_top(1));
        let mut r = r.inset(16);

        ui.label(r.cut_top(18), Style::Small, look::SOFT, Align::Left, "Размер текста и окон");
        r.cut_top(6);
        let sizes = Scale::ALL.map(|s| (format!("{} %", s.percent()), s == self.scale, fits(s, self.screen)));
        if let Some(i) = choice(ui, "size", r.cut_top(38), &sizes) {
            self.orders.push(Order::Scale(Scale::ALL[i]));
        }
        r.cut_top(8);
        let all = sizes.iter().all(|s| s.2);
        let hint = if all { "Super и + или −, программы не закрываются" } else { "Крупнее этот экран не вместит" };
        ui.label(r.cut_top(18), Style::Small, theme::QUIET, Align::Left, hint);
        r.cut_top(16);

        ui.label(r.cut_top(18), Style::Small, look::SOFT, Align::Left, "Гасить, если компьютером не пользуются");
        r.cut_top(6);
        let rests = RESTS.map(|(s, text)| (text.to_owned(), s == self.rest, true));
        if let Some(i) = choice(ui, "rest", r.cut_top(38), &rests) {
            self.orders.push(Order::Rest(RESTS[i].0));
        }
    }

    /// The sign on the panel, in the middle of `r`.
    pub(crate) fn size_sign(&self, ui: &mut Ui, r: Rect) {
        ui.icon(r, 18, Icon::Screen, theme::QUIET);
    }
}

/// The screen in points, and whatever is left over not counted.
pub fn points(scale: Scale, screen: (i32, i32)) -> (i32, i32) {
    let whole = |v: i32| (v as i64 * 100 / scale.percent() as i64) as i32;
    (whole(screen.0), whole(screen.1).max(panel::HEIGHT))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn small_screens_have_small_sizes() {
        let most = |screen| at_most(Scale::Double, screen);
        assert_eq!(most((800, 600)), Scale::Large);
        assert_eq!(most((1024, 768)), Scale::Larger);
        assert_eq!(most((1366, 768)), Scale::Larger);
        assert_eq!(most((1920, 1080)), Scale::Double);
        assert_eq!(most((320, 200)), Scale::Normal);
        assert_eq!(at_most(Scale::Large, (1920, 1080)), Scale::Large);
    }

    #[test]
    fn the_panel_lies_on_the_edge() {
        for screen in [(1366, 768), (1920, 1080), (1023, 767), (801, 603)] {
            for s in Scale::ALL {
                let p = points(s, screen);
                let panel = Rect::new(0, p.1 - panel::HEIGHT, p.0, panel::HEIGHT);
                let r = pixels(s, panel, p, screen);
                assert_eq!((r.x, r.w, r.bottom(), r.h), (0, screen.0, screen.1, s.px(panel::HEIGHT)));
                // What is beside something in points is not over it in pixels.
                let above = pixels(s, Rect::new(p.0 - 348, p.1 - 252, 340, 200), p, screen);
                assert!(above.bottom() < r.y && above.right() < screen.0 && above.w == s.px(340), "{above:?}");
                assert_eq!(s.points(above.w), 340);
            }
        }
    }
}
