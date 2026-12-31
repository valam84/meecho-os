//! The signs on buttons and in lists: lines on a field of 16 by 16, drawn at
//! the size they are wanted.

use meecho_raster::shape::{coverage, polygon, round_rect, segment};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Icon {
    Folder,
    File,
    Text,
    Picture,
    Program,
    Link,
    Drive,
    Home,
    Back,
    Forward,
    Up,
    Refresh,
    Search,
    Plus,
    Trash,
    Edit,
    Copy,
    Close,
    Check,
    Menu,
    Warning,
    ArrowUp,
    ArrowDown,
    ChevronRight,
    Bell,
    Power,
    Window,
    Network,
    Screen,
    /// Empty: what is in it is drawn into it.
    Battery,
    Bolt,
}

/// Half of a line's width.
const PEN: f32 = 0.65;

fn lines(x: f32, y: f32, points: &[(f32, f32)]) -> f32 {
    points.windows(2).map(|p| segment(x, y, p[0], p[1])).fold(f32::MAX, f32::min) - PEN
}

fn outline(x: f32, y: f32, points: &[(f32, f32)]) -> f32 {
    polygon(x, y, points).abs() - PEN
}

fn ring(x: f32, y: f32, cx: f32, cy: f32, r: f32) -> f32 {
    round_rect(x, y, cx, cy, r, r, r).abs() - PEN
}

impl Icon {
    /// How far (x, y) is from the ink.
    fn distance(self, x: f32, y: f32) -> f32 {
        const SHEET: [(f32, f32); 5] = [(3.5, 2.0), (9.5, 2.0), (12.5, 5.0), (12.5, 14.0), (3.5, 14.0)];
        let sheet = || outline(x, y, &SHEET).min(lines(x, y, &[(9.3, 2.2), (9.3, 5.2), (12.3, 5.2)]));
        match self {
            // The only full one: in a list, folders are to be seen first.
            Icon::Folder => round_rect(x, y, 8.0, 8.8, 6.5, 4.7, 1.2)
                .min(round_rect(x, y, 4.6, 4.8, 3.1, 1.8, 1.0)),
            Icon::File => sheet(),
            Icon::Text => sheet()
                .min(lines(x, y, &[(5.8, 8.2), (10.2, 8.2)]))
                .min(lines(x, y, &[(5.8, 11.0), (10.2, 11.0)])),
            Icon::Picture => (round_rect(x, y, 8.0, 8.0, 6.0, 5.0, 1.2).abs() - PEN)
                .min(lines(x, y, &[(2.5, 11.5), (6.0, 8.0), (8.5, 10.5), (10.5, 8.7), (13.5, 11.5)]))
                .min(round_rect(x, y, 10.8, 5.9, 0.9, 0.9, 0.9)),
            Icon::Program => (round_rect(x, y, 8.0, 8.0, 6.0, 5.0, 1.2).abs() - PEN)
                .min(lines(x, y, &[(4.8, 6.2), (6.8, 8.0), (4.8, 9.8)]))
                .min(lines(x, y, &[(8.2, 10.0), (11.0, 10.0)])),
            Icon::Link => sheet()
                .min(lines(x, y, &[(6.0, 11.0), (10.0, 7.5)]))
                .min(lines(x, y, &[(7.2, 7.4), (10.1, 7.4), (10.1, 10.2)])),
            Icon::Drive => (round_rect(x, y, 8.0, 8.0, 6.0, 4.0, 1.2).abs() - PEN)
                .min(lines(x, y, &[(4.5, 9.6), (8.5, 9.6)]))
                .min(round_rect(x, y, 11.2, 9.6, 0.8, 0.8, 0.8)),
            Icon::Home => outline(x, y, &[(3.8, 7.0), (8.0, 3.0), (12.2, 7.0), (12.2, 13.2), (3.8, 13.2)])
                .min(lines(x, y, &[(2.0, 8.5), (8.0, 2.8), (14.0, 8.5)])),
            Icon::Back => lines(x, y, &[(7.5, 3.5), (3.0, 8.0), (7.5, 12.5)])
                .min(lines(x, y, &[(3.0, 8.0), (13.0, 8.0)])),
            Icon::Forward => Icon::Back.distance(16.0 - x, y),
            Icon::Up => Icon::Back.distance(y, x),
            Icon::Refresh => {
                let gap = polygon(x, y, &[(8.0, 8.0), (15.0, 3.0), (15.0, 8.2)]);
                ring(x, y, 8.0, 8.0, 5.0)
                    .max(-gap)
                    .min(lines(x, y, &[(12.9, 2.6), (12.9, 5.6), (9.9, 5.6)]))
            }
            Icon::Search => ring(x, y, 7.0, 7.0, 4.2).min(lines(x, y, &[(10.2, 10.2), (13.5, 13.5)])),
            Icon::Plus => lines(x, y, &[(8.0, 3.0), (8.0, 13.0)]).min(lines(x, y, &[(3.0, 8.0), (13.0, 8.0)])),
            Icon::Trash => outline(x, y, &[(4.2, 4.8), (11.8, 4.8), (11.0, 13.8), (5.0, 13.8)])
                .min(lines(x, y, &[(2.8, 4.8), (13.2, 4.8)]))
                .min(lines(x, y, &[(6.4, 4.6), (6.4, 2.6), (9.6, 2.6), (9.6, 4.6)])),
            Icon::Edit => outline(x, y, &[(3.0, 13.0), (3.6, 10.0), (11.0, 2.6), (13.4, 5.0), (6.0, 12.4)]),
            Icon::Copy => (round_rect(x, y, 9.6, 9.6, 3.9, 3.9, 1.0).abs() - PEN)
                .min(lines(x, y, &[(3.6, 10.2), (2.5, 10.2), (2.5, 2.5), (10.2, 2.5), (10.2, 3.6)])),
            Icon::Close => lines(x, y, &[(4.0, 4.0), (12.0, 12.0)]).min(lines(x, y, &[(12.0, 4.0), (4.0, 12.0)])),
            Icon::Check => lines(x, y, &[(3.2, 8.4), (6.6, 11.8), (12.8, 4.6)]) - 0.2,
            Icon::Menu => [4.0, 8.0, 12.0]
                .map(|l| lines(x, y, &[(3.0, l), (13.0, l)]))
                .into_iter()
                .fold(f32::MAX, f32::min),
            Icon::Warning => outline(x, y, &[(8.0, 2.4), (14.2, 13.4), (1.8, 13.4)])
                .min(lines(x, y, &[(8.0, 6.4), (8.0, 9.6)]))
                .min(round_rect(x, y, 8.0, 11.6, 0.8, 0.8, 0.8)),
            Icon::ArrowUp => polygon(x, y, &[(4.5, 10.0), (11.5, 10.0), (8.0, 6.0)]),
            Icon::ArrowDown => Icon::ArrowUp.distance(x, 16.0 - y),
            Icon::ChevronRight => lines(x, y, &[(6.2, 4.0), (10.2, 8.0), (6.2, 12.0)]),
            Icon::Bell => outline(x, y, &[
                (3.0, 11.6), (4.4, 9.6), (4.4, 6.4), (6.0, 3.9), (8.0, 3.2),
                (10.0, 3.9), (11.6, 6.4), (11.6, 9.6), (13.0, 11.6),
            ])
            .min(lines(x, y, &[(6.8, 13.7), (9.2, 13.7)])),
            Icon::Power => {
                let gap = polygon(x, y, &[(5.4, 0.0), (10.6, 0.0), (8.0, 8.5)]);
                ring(x, y, 8.0, 8.6, 5.0).max(-gap).min(lines(x, y, &[(8.0, 2.4), (8.0, 7.6)]))
            }
            Icon::Window => (round_rect(x, y, 8.0, 8.0, 6.0, 5.0, 1.2).abs() - PEN)
                .min(lines(x, y, &[(2.4, 6.0), (13.6, 6.0)])),
            Icon::Screen => (round_rect(x, y, 8.0, 6.8, 6.2, 4.4, 1.2).abs() - PEN)
                .min(lines(x, y, &[(5.0, 13.6), (11.0, 13.6)]))
                .min(lines(x, y, &[(8.0, 11.2), (8.0, 13.6)])),
            Icon::Battery => (round_rect(x, y, 7.2, 8.0, 5.7, 3.6, 1.4).abs() - PEN)
                .min(lines(x, y, &[(14.6, 6.9), (14.6, 9.1)])),
            Icon::Bolt => polygon(x, y, &[
                (9.6, 1.2), (3.4, 9.2), (7.4, 9.2), (6.2, 14.8), (12.6, 6.6), (8.6, 6.6),
            ]),
            Icon::Network => {
                let node = |cx, cy| round_rect(x, y, cx, cy, 2.2, 1.8, 0.7).abs() - PEN;
                node(8.0, 3.8)
                    .min(node(3.8, 12.2))
                    .min(node(12.2, 12.2))
                    .min(lines(x, y, &[(8.0, 5.8), (8.0, 8.0)]))
                    .min(lines(x, y, &[(3.8, 10.2), (3.8, 8.0), (12.2, 8.0), (12.2, 10.2)]))
            }
        }
    }

    /// Rasterise the outline directly on the device grid, with a one-pixel
    /// antialiasing band regardless of the requested size.
    pub(crate) fn coverage(self, pixels: i32) -> Vec<u8> {
        let scale = 16.0 / pixels as f32;
        let at = |v: i32| (v as f32 + 0.5) * scale;
        (0..pixels * pixels)
            .map(|i| coverage(self.distance(at(i % pixels), at(i / pixels)) / scale) as u8)
            .collect()
    }
}
