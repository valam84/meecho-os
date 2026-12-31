//! A program with a window.

use crate::pane::Pane;
use crate::ui::Ui;
use crate::{theme, Scale};
use meecho_display::{now, Display, Event};
use std::io;
use std::os::fd::BorrowedFd;
use std::time::Duration;

pub trait App {
    fn title(&self) -> String;

    fn ui(&mut self, ui: &mut Ui);

    /// The window's cross.  False: not yet, for instance because the program
    /// asks something first; it ends with `Ui::quit`.
    fn close(&mut self) -> bool {
        true
    }

    /// The least size that the window makes sense at.
    fn min_size(&self) -> (i32, i32) {
        (240, 120)
    }

    /// Descriptors to wake up for, pipes of helpers for instance.
    fn watch(&self) -> Vec<BorrowedFd<'_>> {
        Vec::new()
    }

    /// One of them can be read, or has ended: read what there is, without
    /// waiting for more.  `i` is its place in what `watch` gave.
    fn ready(&mut self, _i: usize) {}

    /// What the user is to be told even if the window is not looked at: what
    /// it is about, and more of it.
    fn tell(&mut self) -> Option<(String, String)> {
        None
    }
}

const SURFACE: u32 = 1;

/// What the desktop is drawn in now.
pub fn scale_of(d: &Display) -> Scale {
    Scale::from_percent(d.screen().scale).unwrap_or_else(theme::scale)
}

/// Show the program's window until it ends.
pub fn run(app: &mut impl App, size: (i32, i32)) -> io::Result<()> {
    let mut d = Display::connect()?;
    let s = d.screen();
    let mut scale = scale_of(&d);
    // Only displayd knows how much room the frame and any panel need.
    // Bound even the first buffer by the screen, then honour its Resize.
    let pixels = |scale: Scale, (w, h)| (scale.px(w).min(s.width as i32), scale.px(h).min(s.height as i32));
    let size = pixels(scale, size);
    d.create_surface(SURFACE, size.0 as u32, size.1 as u32)?;
    let mut title = app.title();
    d.set_title(SURFACE, &title)?;
    let bound = |d: &mut Display, scale: Scale, least: (i32, i32)| {
        let min = pixels(scale, least);
        let max = if scale == Scale::Normal { (0, 0) } else { (s.width, s.height) };
        d.set_limits(SURFACE, (min.0 as u32, min.1 as u32), max)
    };
    bound(&mut d, scale, app.min_size())?;
    let mut pane = Pane::at_scale(SURFACE, size, false, scale);
    loop {
        // Wait for something, take in all there is, show what has come of it.
        let left = |t: u64| Duration::from_micros(t.saturating_sub(now()));
        let mut limit = pane.due().map(left);
        loop {
            let fds = app.watch();
            let (e, ready) = d.next_or(&fds, limit)?;
            drop(fds);
            for i in ready {
                app.ready(i);
                pane.stir();
            }
            let Some(e) = e else { break };
            if let Event::Close { .. } = e {
                if app.close() {
                    return d.destroy_surface(SURFACE);
                }
                pane.stir();
            }
            if let Event::Scale { .. } = e {
                scale = scale_of(&d);
                bound(&mut d, scale, app.min_size())?;
                pane.set_scale(scale);
            }
            pane.take(&mut d, e, &mut |ui: &mut Ui| app.ui(ui))?;
            if pane.ui.is_quit() {
                return d.destroy_surface(SURFACE);
            }
            limit = Some(Duration::ZERO);
        }
        pane.turn(&mut d, &mut |ui: &mut Ui| app.ui(ui))?;
        if pane.ui.is_quit() {
            return d.destroy_surface(SURFACE);
        }
        let new = app.title();
        if new != title {
            d.set_title(SURFACE, &new)?;
            title = new;
        }
        while let Some((about, more)) = app.tell() {
            d.tell(&about, &more)?;
        }
    }
}
