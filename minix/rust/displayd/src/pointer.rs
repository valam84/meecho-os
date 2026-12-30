//! The mouse: from the input server's events, one for each part of a report,
//! back to what a report says.

use meecho_sys::input::{self, RawEvent};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Action {
    /// In pixels.
    Motion { dx: i32, dy: i32 },
    /// In notches, away from the user.
    Wheel(i32),
    Button { button: u32, pressed: bool },
}

/// The parts of a report come in one order: X, Y, the wheel, the buttons.  So
/// X and Y make one motion if they follow each other, and a second X begins
/// the next report.  Motions are never added up over a report: the pointer
/// stops at the edge of the screen, and -100, +50 from there is not -50.
#[derive(Default)]
pub struct Mouse {
    /// A motion along X whose Y may follow, and its time.
    pending: Option<(u64, i32)>,
}

impl Mouse {
    pub fn take(&mut self, e: &RawEvent, mut out: impl FnMut(u64, Action)) {
        let relative = e.flags & input::FLAG_RELATIVE != 0;
        let page = (e.page, e.code);
        if page == (input::PAGE_DESKTOP, input::DESKTOP_Y) && relative {
            let (time, dx) = self.pending.take().unwrap_or((e.time, 0));
            return out(time, Action::Motion { dx, dy: e.value });
        }
        self.end(&mut out);
        match page {
            (input::PAGE_DESKTOP, input::DESKTOP_X) if relative => {
                self.pending = Some((e.time, e.value));
            }
            (input::PAGE_DESKTOP, input::DESKTOP_WHEEL) if relative && e.value != 0 => {
                out(e.time, Action::Wheel(e.value));
            }
            (input::PAGE_BUTTON, button @ 1..=32) => {
                let pressed = e.value != 0;
                out(e.time, Action::Button { button: button as u32, pressed });
            }
            _ => {}
        }
    }

    /// Nothing more has come: the pointer is not kept waiting.
    pub fn end(&mut self, out: &mut impl FnMut(u64, Action)) {
        if let Some((time, dx)) = self.pending.take() {
            out(time, Action::Motion { dx, dy: 0 });
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn run(events: &[(u16, u16, i32)]) -> Vec<Action> {
        let mut mouse = Mouse::default();
        let mut got = Vec::new();
        for (page, code, value) in events {
            let flags = if *page == 1 { input::FLAG_RELATIVE } else { 0 };
            let e = RawEvent { page: *page, code: *code, value: *value, flags, ..Default::default() };
            mouse.take(&e, |_, a| got.push(a));
        }
        mouse.end(&mut |_, a| got.push(a));
        got
    }

    #[test]
    fn reports_come_back() {
        let (x, y, wheel) = (0x30, 0x31, 0x38);
        let motion = |dx, dy| Action::Motion { dx, dy };
        assert_eq!(
            run(&[(1, x, 5), (1, y, -3), (9, 1, 1), (1, x, 1), (1, x, 2), (9, 1, 0), (1, y, 4)]),
            [
                motion(5, -3),
                Action::Button { button: 1, pressed: true },
                motion(1, 0),
                motion(2, 0),
                Action::Button { button: 1, pressed: false },
                motion(0, 4),
            ]
        );
        assert_eq!(run(&[(1, x, 7), (1, wheel, -1)]), [motion(7, 0), Action::Wheel(-1)]);
        assert_eq!(run(&[(9, 0, 1), (0x0d, 0x42, 1), (1, x, 1)]), [motion(1, 0)]);
    }
}
