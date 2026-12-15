//! The disk-swap panel in the right fullscreen side bar (RetroX68K,
//! Chang 2026-12-15).
//!
//! Window operations need no Ctrl key: when the guest is waiting
//! for another disk (software eject, empty-slot retries, or the
//! wrong disk), the panel pops up by itself in the right side bar
//! beside the centered 4:3 picture and the game auto-pauses; the
//! player clicks "next disk" and play resumes. Without a wide
//! enough side bar the launcher's small window pops up instead,
//! driven by the IPC swap counters.
//!
//! The panel is deliberately small: FD1 and FD2 rows (position in
//! the shared list, current disk, next disk, next/eject buttons),
//! one quiet HDD line when a hard disk is mounted, and
//! pause/restart/stop. The top-right minimize shrinks it to a side tab (and
//! clears the automatic pause); it never disappears entirely.
//! The fill is the opaque Retro coffee colour, never translucent.

use common::{info, warn};
use gui::{
    Color, Rect, RectStyle,
    ui::{Align, Truncation, UiContext},
};

use super::Session;
use crate::{config::AspectMode, host::Host};

/// The narrowest right side bar, in logical units, that holds the
/// panel. 1920x1080 gives 240, 1280x720 gives 160; a 4:3 window
/// gives none and the launcher window is the fallback.
pub(super) const MIN_PANEL_BAR: f32 = 140.0;

/// The Retro coffee palette. Every fill is opaque: the panel must
/// read as a solid surface, never a translucent overlay.
const PANEL_FILL: Color = Color::hex(0x1A110B);
const CARD_FILL: Color = Color::hex(0x2A1B10);
const CARD_EDGE: Color = Color::hex(0x4A3220);
const BUTTON_FILL: Color = Color::hex(0x3A2617);
const BUTTON_HOVER: Color = Color::hex(0x54381F);
const BUTTON_DISABLED: Color = Color::hex(0x241710);
const DANGER_FILL: Color = Color::hex(0x6E2B1F);
const DANGER_HOVER: Color = Color::hex(0x8A3828);
const GOLD: Color = Color::hex(0xE8A33D);
const TEXT: Color = Color::hex(0xF3E6D0);
const TEXT_DIM: Color = Color::hex(0xC9B299);
const TEXT_DISABLED: Color = Color::hex(0x8A755C);

const HEADER_H: f32 = 64.0;
const FOOTER_H: f32 = 150.0;

/// One clickable button of the panel.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum MountButton {
    /// Shrink to a side tab (minimize only, never an X that makes
    /// the swap surface disappear).
    Minimize,
    Restore,
    Pause,
    Restart,
    /// Next disk of floppy drive 0/1.
    Next(usize),
    /// Eject floppy drive 0/1.
    Eject(usize),
    Stop,
}

/// One floppy row as the panel shows it.
struct SlotInfo {
    label: String,
    name: String,
    state: String,
    mounted: bool,
    can_next: bool,
    /// The next disk in the shared list.
    extra: String,
}

/// The state of the swap panel of one session.
pub(super) struct MountBezel {
    pub(super) visible: bool,
    /// Shrunk to a tab in the right bar; click restores.
    pub(super) minimized: bool,
    pub(super) dirty: bool,
    /// The drive an auto-pop is asking about, drawn highlighted.
    pub(super) highlight: Option<usize>,
    hover: Option<MountButton>,
    /// The stop button was clicked once; the next click exits.
    pub(super) stop_armed: bool,
    /// Whether relative mouse capture is suspended because the panel
    /// is shown, to be restored when it minimizes. The user's capture
    /// wish stays in `Session::mouse_captured`.
    pub(super) capture_suspended: bool,
    /// Whether the missing-GUI-font warning was already logged.
    gui_warned: bool,
    /// The bounds and aspect of the last drawn layout, to notice a
    /// window resize or a guest mode change.
    last_layout: Option<(u32, u32, u32)>,
}

impl MountBezel {
    pub(super) fn new() -> Self {
        Self {
            visible: false,
            minimized: false,
            dirty: true,
            highlight: None,
            hover: None,
            stop_armed: false,
            capture_suspended: false,
            gui_warned: false,
            last_layout: None,
        }
    }
}

/// Predicted Human68k drive letters for FD1/FD2. The boot device is
/// always A:; swapping media never reassigns letters.
fn predicted_letters(boot_slot: &str) -> [char; 2] {
    if boot_slot == "hdd1" {
        ['B', 'C']
    } else {
        ['A', 'B']
    }
}

/// The panel rectangle in the right side bar of `game` inside a
/// target of `bounds`, or `None` when the bar is too narrow.
pub(super) fn panel_rect(game: Rect, bounds: (f32, f32)) -> Option<Rect> {
    let x = game.x + game.width;
    let width = bounds.0 - x;
    if width < MIN_PANEL_BAR {
        return None;
    }
    Some(Rect::new(x, 0.0, width, bounds.1))
}

/// The two floppy card rectangles. Cards cap in height so tall
/// screens get breathing room instead of empty card middles.
fn card_rects(panel: Rect) -> [Rect; 2] {
    let pad = 8.0;
    let inner_x = panel.x + pad;
    let inner_w = panel.width - pad * 2.0;
    let card_h = ((panel.height - HEADER_H - FOOTER_H - 10.0) / 2.0).clamp(104.0, 186.0);
    [
        Rect::new(inner_x, HEADER_H, inner_w, card_h),
        Rect::new(inner_x, HEADER_H + card_h + 10.0, inner_w, card_h),
    ]
}

/// The button rectangles of the panel, in draw order. Geometry
/// depends on `panel` alone.
fn button_rects(panel: Rect, minimized: bool) -> Vec<(MountButton, Rect)> {
    let mut buttons = Vec::new();
    if minimized {
        buttons.push((
            MountButton::Restore,
            Rect::new(panel.x + 4.0, 6.0, panel.width - 8.0, 40.0),
        ));
        return buttons;
    }
    let pad = 8.0;
    let inner_x = panel.x + pad;
    let inner_w = panel.width - pad * 2.0;
    // Minimize lives at the top right, always.
    buttons.push((
        MountButton::Minimize,
        Rect::new(panel.x + panel.width - 76.0, 6.0, 68.0, 32.0),
    ));
    for (drive, card) in card_rects(panel).into_iter().enumerate() {
        let btn_y = card.y + card.height - 42.0;
        let btn_w = (inner_w - 22.0) / 2.0;
        buttons.push((
            MountButton::Next(drive),
            Rect::new(inner_x + 8.0, btn_y, btn_w, 34.0),
        ));
        buttons.push((
            MountButton::Eject(drive),
            Rect::new(inner_x + 14.0 + btn_w, btn_y, btn_w, 34.0),
        ));
    }
    let half_w = (inner_w - 8.0) / 2.0;
    buttons.push((
        MountButton::Pause,
        Rect::new(inner_x, panel.height - FOOTER_H + 8.0, half_w, 38.0),
    ));
    buttons.push((
        MountButton::Restart,
        Rect::new(
            inner_x + half_w + 8.0,
            panel.height - FOOTER_H + 8.0,
            half_w,
            38.0,
        ),
    ));
    buttons.push((
        MountButton::Stop,
        Rect::new(inner_x, panel.height - FOOTER_H + 54.0, inner_w, 38.0),
    ));
    buttons
}

/// Display name for an HDD image: the original HDI name from the
/// launcher sidecar when present, else the file name.
fn hdd_display_name(path: &std::path::Path) -> String {
    let file = path
        .file_name()
        .map(|name| name.to_string_lossy().into_owned())
        .unwrap_or_else(|| "-".to_owned());
    let lower = file.to_ascii_lowercase();
    let sidecar = |name: &str| -> String {
        path.parent()
            .map(|dir| dir.join(name))
            .and_then(|p| std::fs::read_to_string(p).ok())
            .unwrap_or_default()
    };
    let value = |text: &str, key: &str| -> String {
        text.lines()
            .find_map(|line| line.strip_prefix(key))
            .unwrap_or_default()
            .trim()
            .to_owned()
    };
    let source = if lower == "hdd1-from-hdi.hdf" || lower == "hdd2-from-hdi.hdf" {
        value(&sidecar(&lower.replace(".hdf", ".txt")), "source=")
    } else {
        String::new()
    };
    if source.is_empty() {
        file
    } else {
        std::path::Path::new(&source)
            .file_name()
            .map(|name| name.to_string_lossy().into_owned())
            .unwrap_or(file)
    }
}

/// The side-bar geometry for one window size: the letterboxed game
/// picture and the whole target, in logical units.
pub(super) struct SideBarLayout {
    game: Rect,
    bounds: (f32, f32),
}

impl SideBarLayout {
    pub(super) fn game_rect(&self) -> Rect {
        self.game
    }
    pub(super) fn bounds(&self) -> (f32, f32) {
        self.bounds
    }
}

impl Session {
    /// The display aspect ratio of the game picture.
    fn display_aspect(&self) -> f32 {
        match self.config.aspect_mode {
            AspectMode::Aspect4By3 => 4.0 / 3.0,
            AspectMode::Aspect1By1 => {
                let (width, height) = self.machine.display_dimensions();
                if height == 0 {
                    4.0 / 3.0
                } else {
                    width as f32 / height as f32
                }
            }
        }
    }

    /// The side-bar layout for the current window, in logical units.
    pub(super) fn side_bar_layout(&self, host: &Host) -> SideBarLayout {
        let (pixels_w, pixels_h) = host.window.size_in_pixels();
        let scale = host.window.display_scale();
        let scale = if scale.is_finite() && scale > 0.0 {
            scale
        } else {
            1.0
        };
        let width = pixels_w as f32 / scale;
        let height = pixels_h as f32 / scale;
        let aspect = self.display_aspect();
        let aspect = if aspect.is_finite() && aspect > 0.0 {
            aspect
        } else {
            4.0 / 3.0
        };
        let game_width = width.min(height * aspect);
        let game_height = game_width / aspect;
        SideBarLayout {
            game: Rect::new(
                (width - game_width) / 2.0,
                (height - game_height) / 2.0,
                game_width,
                game_height,
            ),
            bounds: (width, height),
        }
    }

    /// A window-coordinate point in logical units, the units of the
    /// layout. Matches the conversion of the GUI host: window
    /// coordinates times pixel density over display scale.
    pub(super) fn logical_point(&self, host: &Host, x: f32, y: f32) -> (f32, f32) {
        let density = host.window.pixel_density();
        let scale = host.window.display_scale();
        let factor = if density.is_finite() && density > 0.0 && scale.is_finite() && scale > 0.0 {
            density / scale
        } else {
            1.0
        };
        (x * factor, y * factor)
    }

    /// Suspends relative mouse capture while the panel is shown, so
    /// the OS cursor is visible over the right bar. The capture wish
    /// stays in `mouse_captured` and is restored when the panel
    /// minimizes.
    pub(super) fn suspend_mouse_capture_for_bezel(&mut self, host: &Host) {
        if !self.mouse_captured || self.mount_bezel.capture_suspended {
            return;
        }
        match host.window.set_relative_mouse_mode(false) {
            Ok(()) => {
                self.mount_bezel.capture_suspended = true;
                self.release_mouse_buttons();
            }
            Err(error) => warn!("Failed to release the relative mouse mode: {error}"),
        }
    }

    /// One frame of the right side bar, called beside
    /// `update_overlay` while the game runs. Never pauses the
    /// emulation. While a modal overlay is open the overlay owns
    /// the scene, so the panel does not draw.
    pub(crate) fn update_mount_bezel(&mut self, host: &mut Host) {
        if self.overlay.is_some()
            || (!self.mount_bezel.visible && !self.mount_bezel.minimized)
        {
            return;
        }
        if host.gui.is_none() {
            if !self.mount_bezel.gui_warned {
                self.mount_bezel.gui_warned = true;
                warn!(
                    "The side bar cannot draw because the GUI font did not load; \
                     the mount panel stays hidden"
                );
            }
            return;
        }
        let layout = self.side_bar_layout(host);
        let Some(panel) = panel_rect(layout.game_rect(), layout.bounds()) else {
            // 4:3 window: no side bar, nothing over the picture.
            // Keep the dirty flag so the first frame with a bar
            // (going fullscreen) draws at once.
            return;
        };
        let key = (
            layout.bounds.0 as u32,
            layout.bounds.1 as u32,
            self.display_aspect().to_bits(),
        );
        if self.mount_bezel.last_layout != Some(key) {
            self.mount_bezel.last_layout = Some(key);
            self.mount_bezel.dirty = true;
        }
        if !self.mount_bezel.dirty {
            return;
        }
        self.mount_bezel.dirty = false;
        host.update_gui_window();
        let session = &*self;
        if let Some(gui) = host.gui.as_mut() {
            gui.pass(|context| {
                session.draw_mount_bezel(context, panel);
            });
        }
    }

    /// Marks the side-bar scene stale, for example after a modal
    /// overlay overwrote it or the window changed size.
    pub(crate) fn mount_bezel_mark_dirty(&mut self) {
        self.mount_bezel.dirty = true;
        self.mount_bezel.last_layout = None;
    }

    /// The two floppy rows for the panel, from the live state.
    fn mount_slot_infos(&self) -> [SlotInfo; 2] {
        let letters = predicted_letters(self.boot_slot);
        [0, 1].map(|drive| {
            let entries = self.floppy_entries(drive);
            let index = self.floppy_index(drive);
            let next = self.next_floppy_index(drive);
            SlotInfo {
                label: format!("FD{} [{}:]", drive + 1, letters[drive]),
                name: index
                    .and_then(|index| entries.get(index))
                    .map(|entry| entry.name.clone())
                    .unwrap_or_else(|| "-".to_owned()),
                state: match index {
                    Some(index) => format!("已掛載 {}/{}", index + 1, entries.len()),
                    None if entries.is_empty() => "未掛載".to_owned(),
                    None => format!("未掛載（清單 {} 片）", entries.len()),
                },
                mounted: index.is_some(),
                can_next: next.is_some(),
                extra: match next {
                    Some(next) => format!("下一片：{}", entries[next].name),
                    None if entries.is_empty() => "清單沒有映像".to_owned(),
                    None => "沒有下一片".to_owned(),
                },
            }
        })
    }

    /// The one quiet HDD line, when a hard disk is mounted.
    fn hdd_line(&self) -> Option<String> {
        let names: Vec<String> = [&self.config.hdd1, &self.config.hdd2]
            .into_iter()
            .enumerate()
            .filter_map(|(slot, path)| {
                path.as_ref()
                    .map(|path| format!("HDD{} {}", slot + 1, hdd_display_name(path)))
            })
            .collect();
        if names.is_empty() {
            None
        } else {
            Some(format!("{}（停機後更換）", names.join(" · ")))
        }
    }

    /// Whether the right side bar can hold the panel at all. An
    /// auto-pop shows the panel when this holds, and calls the
    /// launcher window through IPC when it does not.
    pub(super) fn mount_panel_available(&self, host: &Host) -> bool {
        if host.gui.is_none() {
            return false;
        }
        let layout = self.side_bar_layout(host);
        panel_rect(layout.game_rect(), layout.bounds()).is_some()
    }

    /// Whether the panel is shown and can draw in the right bar.
    pub(crate) fn mount_bezel_shown(&self, host: &Host) -> bool {
        (self.mount_bezel.visible || self.mount_bezel.minimized)
            && self.mount_panel_available(host)
    }

    /// Legacy toggle (no longer taught: the panel pops up by itself
    /// and minimizes from its top-right button). Without a side bar
    /// the launcher window is called through the IPC show counter.
    pub(super) fn toggle_mount_bezel(&mut self, host: &mut Host) {
        if self.mount_bezel.visible {
            self.minimize_mount_bezel(host);
            return;
        }
        if self.mount_bezel.minimized {
            self.mount_bezel.minimized = false;
            self.mount_bezel.visible = true;
            self.mount_bezel.dirty = true;
            self.suspend_mouse_capture_for_bezel(host);
            return;
        }
        if self.mount_panel_available(host) {
            self.mount_bezel.visible = true;
            self.mount_bezel.dirty = true;
            self.mount_bezel.stop_armed = false;
            self.suspend_mouse_capture_for_bezel(host);
            info!("Swap panel shown in the right side bar");
        } else {
            self.mount_show_requests += 1;
            info!("Mount window requested (no side bar)");
        }
    }

    /// Shrinks the panel to the side tab. Minimizing an auto-popped
    /// panel is the player saying "not now": the automatic pause
    /// clears and the game resumes. A manual pause is untouched.
    fn minimize_mount_bezel(&mut self, host: &mut Host) {
        self.mount_bezel.visible = false;
        self.mount_bezel.minimized = true;
        self.mount_bezel.stop_armed = false;
        self.mount_bezel.hover = None;
        self.mount_bezel.highlight = None;
        self.resume_auto();
        // The scene must be redrawn as the shrunk side tab.
        self.mount_bezel_mark_dirty();
        if self.mount_bezel.capture_suspended {
            self.mount_bezel.capture_suspended = false;
            if self.mouse_captured
                && let Err(error) = host.window.set_relative_mouse_mode(true)
            {
                common::warn!("Failed to restore the relative mouse mode: {error}");
            }
        }
        info!("Swap panel minimized to the side tab");
    }

    /// Draws the panel into the pass. The panel owns the right
    /// side bar while it is shown.
    pub(super) fn draw_mount_bezel(&self, context: &mut UiContext, panel: Rect) {
        let theme = context.theme;
        if self.mount_bezel.minimized {
            // The shrunk tab: the swap surface never disappears.
            let tab = Rect::new(panel.x + 4.0, 6.0, panel.width - 8.0, 40.0);
            context.rect(
                tab,
                &RectStyle::filled(PANEL_FILL, theme.radius).with_stroke(1.0, GOLD),
            );
            let mut style = theme.small();
            style = style.with_color(TEXT);
            context.text_centered(tab, &style, "換片 MOUNTS ▸");
            return;
        }
        context.fill(panel, PANEL_FILL);
        let pad = 8.0;
        let inner = Rect::new(panel.x + pad, 0.0, panel.width - pad * 2.0, panel.height);
        let mut title_style = theme.title();
        title_style = title_style.with_color(GOLD);
        context.text_left(
            Rect::new(inner.x, 6.0, inner.width - 76.0, 32.0),
            &title_style,
            "換片 MOUNTS",
        );
        let boot = match self.boot_slot {
            "hdd1" => "開機碟 HDD1 [A:]",
            "fd1" => "開機碟 FD1 [A:]",
            _ => "開機碟 ?",
        };
        let boot_line = if self.auto_paused {
            format!("{boot} · 已自動暫停")
        } else if self.host_paused {
            format!("{boot} · 已暫停 PAUSED")
        } else {
            boot.to_string()
        };
        context.text_left(
            Rect::new(inner.x, 38.0, inner.width, 20.0),
            &theme.small().with_color(TEXT_DIM),
            &boot_line,
        );

        // Gold rule under the header, echoing the launcher menu.
        context.fill(Rect::new(inner.x, 60.0, inner.width, 2.0), GOLD);
        let slots = self.mount_slot_infos();
        for (drive, (card, info)) in card_rects(panel).into_iter().zip(&slots).enumerate() {
            let highlighted = self.mount_bezel.highlight == Some(drive);
            context.rect(
                card,
                &RectStyle::filled(CARD_FILL, theme.panel_radius)
                    .with_stroke(if highlighted { 2.0 } else { 1.0 }, if highlighted { GOLD } else { CARD_EDGE }),
            );
            if info.mounted {
                context.fill(
                    Rect::new(card.x, card.y + 8.0, 3.0, card.height - 16.0),
                    GOLD,
                );
            }
            let text_x = card.x + 10.0;
            let text_w = card.width - 18.0;
            let mut label_style = theme.body();
            label_style = label_style.with_color(if highlighted || info.mounted {
                TEXT
            } else {
                TEXT_DIM
            });
            context.text_left(
                Rect::new(text_x, card.y + 10.0, text_w, 22.0),
                &label_style,
                &info.label,
            );
            // Middle truncation keeps the extension visible.
            context.text_in(
                Rect::new(text_x, card.y + 36.0, text_w, 20.0),
                &theme.small().with_color(if info.mounted {
                    TEXT
                } else {
                    TEXT_DISABLED
                }),
                &info.name,
                Align::Start,
                Truncation::Middle,
            );
            context.text_left(
                Rect::new(text_x, card.y + 60.0, text_w, 18.0),
                &theme.small().with_color(TEXT_DIM),
                &info.state,
            );
            if card.height >= 132.0 {
                context.text_in(
                    Rect::new(text_x, card.y + 82.0, text_w, 18.0),
                    &theme.small().with_color(TEXT_DIM),
                    &info.extra,
                    Align::Start,
                    Truncation::Middle,
                );
            }
        }

        // One quiet HDD line under the floppy cards, when mounted.
        if let Some(line) = self.hdd_line() {
            let cards = card_rects(panel);
            let y = cards[1].y + cards[1].height + 10.0;
            if y + 18.0 < panel.height - FOOTER_H {
                context.text_in(
                    Rect::new(inner.x, y, inner.width, 18.0),
                    &theme.small().with_color(TEXT_DIM),
                    &line,
                    Align::Start,
                    Truncation::Middle,
                );
            }
        }

        for (button, rect) in button_rects(panel, self.mount_bezel.minimized) {
            let (label, enabled, danger) = match button {
                MountButton::Minimize => ("— 縮小".to_owned(), true, false),
                MountButton::Restore => ("換片 MOUNTS".to_owned(), true, false),
                MountButton::Pause => (
                    if self.host_paused {
                        "繼續 Resume".to_owned()
                    } else {
                        "暫停 Pause".to_owned()
                    },
                    true,
                    false,
                ),
                MountButton::Restart => ("重啟 Restart".to_owned(), true, false),
                MountButton::Next(drive) => {
                    ("下一片 Next".to_owned(), slots[drive].can_next, false)
                }
                MountButton::Eject(drive) => {
                    ("退片 Eject".to_owned(), slots[drive].mounted, false)
                }
                MountButton::Stop => (
                    if self.mount_bezel.stop_armed {
                        "再按一次確認停機".to_owned()
                    } else {
                        "停機 STOP（結束遊戲）".to_owned()
                    },
                    true,
                    true,
                ),
            };
            let hovered = self.mount_bezel.hover == Some(button);
            let fill = if !enabled {
                BUTTON_DISABLED
            } else if danger {
                if hovered { DANGER_HOVER } else { DANGER_FILL }
            } else if hovered {
                BUTTON_HOVER
            } else {
                BUTTON_FILL
            };
            context.rect(
                rect,
                &RectStyle::filled(fill, theme.radius).with_stroke(1.0, CARD_EDGE),
            );
            let mut style = theme.small();
            style = style.with_color(if enabled { TEXT } else { TEXT_DISABLED });
            while style.size > 9.0 && context.measure(&style, &label) > rect.width - 6.0 {
                style = style.with_size(style.size - 1.0);
            }
            context.text_centered(rect, &style, &label);
        }

        context.text_left(
            Rect::new(inner.x, panel.height - 44.0, inner.width, 20.0),
            &theme.small().with_color(TEXT_DIM),
            "需要換片時自動跳出，點下一片繼續",
        );
        context.text_left(
            Rect::new(inner.x, panel.height - 24.0, inner.width, 20.0),
            &theme.small().with_color(TEXT_DIM),
            "縮小後繼續遊戲，面板留在右邊",
        );
    }

    /// The panel button at a logical point, with its enabled state.
    fn mount_button_at(&self, host: &Host, x: f32, y: f32) -> Option<MountButton> {
        let layout = self.side_bar_layout(host);
        let panel = panel_rect(layout.game_rect(), layout.bounds())?;
        if !panel.contains(x, y) {
            return None;
        }
        let slots = self.mount_slot_infos();
        button_rects(panel, self.mount_bezel.minimized)
            .into_iter()
            .find(|(button, rect)| {
                rect.contains(x, y)
                    && match button {
                        MountButton::Minimize
                        | MountButton::Restore
                        | MountButton::Pause
                        | MountButton::Restart
                        | MountButton::Stop => true,
                        MountButton::Next(drive) => slots[*drive].can_next,
                        MountButton::Eject(drive) => slots[*drive].mounted,
                    }
            })
            .map(|(button, _)| button)
    }

    /// Pointer motion over the panel. Returns whether the motion is
    /// panel territory and must not reach the guest mouse.
    pub(super) fn mount_bezel_mouse_motion(&mut self, x: f32, y: f32, host: &Host) -> bool {
        if !self.mount_bezel_shown(host) || self.mouse_capture_active() {
            return false;
        }
        let (x, y) = self.logical_point(host, x, y);
        let layout = self.side_bar_layout(host);
        let Some(panel) = panel_rect(layout.game_rect(), layout.bounds()) else {
            return false;
        };
        let hover = self.mount_button_at(host, x, y);
        if hover != self.mount_bezel.hover {
            self.mount_bezel.hover = hover;
            self.mount_bezel.dirty = true;
        }
        panel.contains(x, y)
    }

    /// A left click on the panel. Returns whether it is consumed.
    pub(super) fn mount_bezel_mouse_button(
        &mut self,
        x: f32,
        y: f32,
        pressed: bool,
        host: &mut Host,
    ) -> bool {
        if !self.mount_bezel_shown(host) || self.mouse_capture_active() {
            return false;
        }
        let (x, y) = self.logical_point(host, x, y);
        let layout = self.side_bar_layout(host);
        let Some(panel) = panel_rect(layout.game_rect(), layout.bounds()) else {
            return false;
        };
        if !panel.contains(x, y) {
            return false;
        }
        if !pressed {
            return true;
        }
        self.release_mouse_buttons();
        match self.mount_button_at(host, x, y) {
            Some(MountButton::Minimize) => self.minimize_mount_bezel(host),
            Some(MountButton::Restore) => {
                self.mount_bezel.minimized = false;
                self.mount_bezel.visible = true;
                self.mount_bezel.dirty = true;
                self.suspend_mouse_capture_for_bezel(host);
            }
            Some(MountButton::Pause) => {
                if self.auto_paused && !self.manual_paused {
                    // The pause button on an auto-popped panel is
                    // "continue": clear the automatic pause.
                    self.resume_auto();
                } else {
                    let paused = !self.manual_paused;
                    self.set_manual_paused(paused);
                }
                self.mount_bezel.dirty = true;
            }
            Some(MountButton::Restart) => {
                self.resume_all();
                self.swap_drive = None;
                self.swap_reason = "none";
                self.restart_requested = true;
                self.mount_bezel.dirty = true;
            }
            Some(MountButton::Next(drive)) => {
                self.mount_bezel.stop_armed = false;
                // A successful swap clears the automatic pause.
                self.next_removable(drive);
                self.mount_bezel.dirty = true;
            }
            Some(MountButton::Eject(drive)) => {
                self.mount_bezel.stop_armed = false;
                self.eject_floppy(drive);
                self.mount_bezel.dirty = true;
            }
            Some(MountButton::Stop) => {
                if self.mount_bezel.stop_armed {
                    info!("Swap panel stop confirmed; exiting the game");
                    self.request_exit(super::SessionExit::UserExit);
                } else {
                    self.mount_bezel.stop_armed = true;
                    self.mount_bezel.dirty = true;
                }
            }
            None => {
                if self.mount_bezel.stop_armed {
                    self.mount_bezel.stop_armed = false;
                    self.mount_bezel.dirty = true;
                }
            }
        }
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn panel_lives_in_the_right_bar_at_1080p() {
        // 1920x1080, 4:3 game 1440x1080 centered: bars are 240 wide.
        let game = Rect::new(240.0, 0.0, 1440.0, 1080.0);
        let panel = panel_rect(game, (1920.0, 1080.0)).expect("right bar holds the panel");
        assert_eq!(panel.x, 1680.0);
        assert_eq!(panel.width, 240.0);
        assert_eq!(panel.height, 1080.0);
        for (_, rect) in button_rects(panel, false) {
            assert!(rect.x >= panel.x && rect.x + rect.width <= panel.x + panel.width);
            assert!(rect.y >= 0.0 && rect.y + rect.height <= panel.height);
            // No button ever covers the game picture.
            assert!(rect.x >= game.x + game.width);
        }
    }

    #[test]
    fn panel_fits_the_720p_bar_and_refuses_a_4_by_3_window() {
        let game = Rect::new(160.0, 0.0, 960.0, 720.0);
        let panel = panel_rect(game, (1280.0, 720.0)).expect("160px bar holds the panel");
        assert_eq!(panel.width, 160.0);
        for (_, rect) in button_rects(panel, true) {
            assert!(rect.x + rect.width <= panel.x + panel.width);
            assert!(rect.y + rect.height <= panel.height);
        }
        let windowed = Rect::new(0.0, 0.0, 1280.0, 960.0);
        assert!(panel_rect(windowed, (1280.0, 960.0)).is_none());
    }

    #[test]
    fn only_floppy_rows_have_buttons_and_minimize_is_top_right() {
        let panel = Rect::new(1680.0, 0.0, 240.0, 1080.0);
        let buttons = button_rects(panel, false);
        let drives: Vec<usize> = buttons
            .iter()
            .filter_map(|(button, _)| match button {
                MountButton::Next(drive) | MountButton::Eject(drive) => Some(*drive),
                _ => None,
            })
            .collect();
        assert_eq!(drives, [0, 0, 1, 1], "FD1/FD2 next+eject, no CD/HDD rows");
        let (button, rect) = buttons[0];
        assert_eq!(button, MountButton::Minimize);
        assert!(rect.y < HEADER_H, "minimize sits in the header");
        assert!(
            rect.x + rect.width >= panel.x + panel.width - 8.0,
            "minimize sits at the top right"
        );
        // Pause/restart/stop are all present below the cards.
        for wanted in [MountButton::Pause, MountButton::Restart, MountButton::Stop] {
            assert!(buttons.iter().any(|(button, _)| *button == wanted));
        }
    }

    #[test]
    fn letters_follow_the_boot_device() {
        assert_eq!(predicted_letters("fd1"), ['A', 'B']);
        assert_eq!(predicted_letters("hdd1"), ['B', 'C']);
    }
}
