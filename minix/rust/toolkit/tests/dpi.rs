//! The same controls on each device grid. Reference files are binary PPM,
//! including the header, so a size change also fails the comparison.

use meecho_toolkit::*;

const SCALES: [Scale; 4] = [Scale::Normal, Scale::Large, Scale::Larger, Scale::Double];

#[test]
fn pictures() {
    for scale in SCALES {
        let (w, h) = (scale.px(152), scale.px(48));
        let mut ui = Ui::at_scale(scale);
        ui.pass(Input::default(), (w, h), |ui| {
            assert_eq!(ui.area(), Rect::new(0, 0, 152, 48));
            let mut row = ui.area().inset(8);
            let icon = row.cut_right(32);
            ui.icon(icon, 19, Icon::Home, theme::ACCENT);
            ui.rule(row.cut_right(1));
            row.cut_right(7);
            ui.push_button("add", row, Some(Icon::Plus), "Файл", Weight::Main, true);
        });
        ui.compare(&mut Damage::default());
        let mut pixels = vec![0; (w * h) as usize];
        let mut c = Canvas::new(&mut pixels, w, h, w as usize).unwrap();
        ui.paint(&mut c, Rect::new(0, 0, w, h));
        let mut ppm = format!("P6\n{w} {h}\n255\n").into_bytes();
        for p in pixels {
            ppm.extend_from_slice(&p.to_be_bytes()[1..]);
        }
        let name = format!("tests/golden/{}.ppm", scale.px(100));
        let expected = std::fs::read(&name).unwrap();
        assert_eq!(ppm.len(), expected.len(), "{name}");
        let diff = ppm.iter().zip(expected).position(|(a, b)| *a != b);
        assert_eq!(diff, None, "{name}: first differing byte");
    }
}

#[test]
fn selection_scroll_and_partial_damage() {
    for scale in SCALES {
        // A resize can leave a partial last point on either axis.
        let size = (scale.px(320) - 1, scale.px(240) - 1);
        let mut ui = Ui::at_scale(scale);
        let mut field = Field::new("дом и сад");
        let mut scroll = Scroll::default();
        let mut kept = vec![0; (size.0 * size.1) as usize];
        let mut pass = |input| {
            ui.pass(input, size, |ui| {
                let mut body = ui.area();
                ui.field("name", body.cut_top(theme::CONTROL), &mut field, "");
                let top = ui.scroll("body", body, &mut scroll, 900);
                ui.clipped(body, |ui| {
                    ui.text(5, 35 - top, Style::Title, theme::TEXT, "Список");
                });
            });
            let mut damage = Damage::default();
            ui.compare(&mut damage);
            let (w, h) = size;
            let mut c = Canvas::new(&mut kept, w, h, w as usize).unwrap();
            for r in damage.rects() {
                assert!(c.bounds().contains(r));
                ui.paint(&mut c, *r);
            }
            let mut full = vec![0; kept.len()];
            let mut c = Canvas::new(&mut full, w, h, w as usize).unwrap();
            ui.paint(&mut c, Rect::new(0, 0, w, h));
            assert!(kept == full);
            assert!(
                kept.iter().all(|p| *p != 0),
                "the last pixel is painted too"
            );
        };
        let at = |x, y| Input {
            pointer: Some((scale.px(x), scale.px(y))),
            focused: true,
            ..Input::default()
        };
        let end = 10 + Ui::at_scale(scale).width(Style::Body, "дом");
        pass(Input {
            pressed: Some((1, 1)),
            ..at(10, 12)
        });
        pass(at(end, 12));
        pass(Input {
            released: Some(1),
            ..at(end, 12)
        });
        pass(Input {
            wheel: 84,
            ..at(50, 100)
        });
        pass(Input {
            now: 2_000_000,
            ..at(50, 100)
        });
        assert_eq!(field.selected(), "дом");
        assert_eq!(scroll.target(), 84);
    }
}

#[test]
fn menu_and_dialog_at_the_bottom_right() {
    for scale in SCALES {
        let size = (scale.px(500), scale.px(300));
        let mut ui = Ui::at_scale(scale);
        for dialog in [false, true] {
            let (x, y) = if dialog { (395, 193) } else { (380, 263) };
            let input = Input {
                pointer: Some((scale.px(x), scale.px(y))),
                ..Input::default()
            };
            let mut answer = None;
            for input in [
                input,
                Input {
                    now: 2_000_000,
                    pressed: Some((1, 1)),
                    ..input
                },
                Input {
                    now: 2_100_000,
                    released: Some(1),
                    ..input
                },
            ] {
                ui.pass(input, size, |ui| {
                    answer = if dialog {
                        ui.ask("ask", "Файл", "Удалить?", &[("Да", Weight::Main)], 0)
                    } else {
                        ui.menu("menu", (490, 290), &[Item::new("Файл")])
                    };
                });
            }
            assert_eq!(
                answer,
                Some(Answer::Chosen(0)),
                "{scale:?}, dialog: {dialog}"
            );
        }
    }
}

#[test]
fn layout_stays_in_points() {
    let original = Ui::at_scale(Scale::Normal);
    for scale in SCALES {
        let ui = Ui::at_scale(scale);
        for style in [
            Style::Small,
            Style::Body,
            Style::Bold,
            Style::Title,
            Style::Code,
        ] {
            let text = "Тестовый файл 123.txt";
            assert_eq!(
                ui.line_height(style),
                original.line_height(style),
                "{scale:?} {style:?}"
            );
            assert_eq!(ui.width(style, text), original.width(style, text));
            assert_eq!(ui.wrap(style, text, 92), original.wrap(style, text, 92));
        }
    }
}

#[test]
fn closing_a_layer_restores_focus_without_another_event() {
    for scale in SCALES {
        let mut ui = Ui::at_scale(scale);
        let size = (scale.px(400), scale.px(300));
        let input = Input {
            now: 1_000_000,
            focused: true,
            ..Input::default()
        };
        ui.pass(input, size, |ui| {
            ui.layer("question", |_, _| {});
        });
        // The first frame without the dialog still belonged to it.
        ui.pass(input, size, |ui| assert!(!ui.is_live()));
        assert_eq!(ui.wake(), Some(input.now));
        ui.pass(input, size, |ui| assert!(ui.is_live()));
        assert_eq!(ui.wake(), None);
    }
}
