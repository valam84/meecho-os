//! The windows while Alt-Tab goes through them.

use crate::{look, Shell};
use meecho_display::state;
use meecho_toolkit::{theme, Align, Icon, Rect, Style, Ui};

const ROW: i32 = 44;
const MOST: usize = 12;
const WIDTH: i32 = 460;

/// The order they had when it began: it changes with every step.
#[derive(Clone, Debug, PartialEq)]
pub struct Switch {
    pub windows: Vec<u32>,
    pub at: u32,
}

impl Switch {
    /// No higher than `room`: the list moves then.
    pub fn size(&self, room: i32) -> (i32, i32) {
        let most = ((room - 16) / ROW).clamp(1, MOST as i32);
        (WIDTH, most.min(self.windows.len() as i32) * ROW + 16)
    }
}

impl Shell {
    /// `window` is the one chosen now, 0 the end of it.
    pub fn switching(&mut self, window: u32) {
        self.changed = true;
        self.switch = match self.switch.take() {
            _ if window == 0 => None,
            Some(s) => Some(Switch { at: window, ..s }),
            None => Some(Switch { windows: self.desk.recent.clone(), at: window }),
        };
    }

    pub fn switch_ui(&mut self, ui: &mut Ui) {
        ui.set_ground(look::ground());
        let Some(s) = &self.switch else { return };
        let mut r = ui.area().inset(8);
        let most = (r.h / ROW).max(1) as usize;
        let at = s.windows.iter().position(|w| *w == s.at).unwrap_or(0);
        // The mark slides from one to the other.
        let first = (at + 1).saturating_sub(most);
        let y = ui.moving(ui.id("mark"), (at - first) as f32 * ROW as f32);
        let mark = Rect::new(r.x, r.y + y.round() as i32, r.w, ROW);
        ui.round(mark, 8, look::warm(0.14));
        ui.round(Rect::new(mark.x, mark.y + 12, 3, ROW - 24), 1, theme::solid(theme::ACCENT));
        for number in s.windows.iter().skip(first).take(most) {
            let mut row = r.cut_top(ROW);
            let Some(w) = self.desk.window(*number) else { continue };
            row.cut_left(14);
            row.cut_right(12);
            let sign = row.cut_left(20);
            let hung = w.is(state::HUNG);
            let icon = if hung { Icon::Warning } else { self.signs.get(&w.pid).copied().unwrap_or(Icon::Window) };
            ui.icon(sign, 20, icon, if hung { theme::WARN } else { theme::ACCENT });
            row.cut_left(14);
            let chosen = *number == s.at;
            let (style, color) = if chosen { (Style::Bold, theme::STRONG) } else { (Style::Body, theme::TEXT) };
            ui.label(row, style, color, Align::Left, &w.title);
        }
    }
}
