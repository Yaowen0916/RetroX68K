//! The F2 virtual Japanese keyboard: a non-modal special-key bezel in the
//! fullscreen side bars (RetroX68K, Chang 2026-12-14).
//!
//! Design (shared with the PC-98 bezel, see
//! `koukai2-pc98/VIRTUAL_KEYBOARD.md`): per-game F2 setting, default off;
//! when on, cheat functions are disabled (the X68000 session currently has
//! no cheats, and none may claim F11, which is the guest XF1 key);
//! Alt+Enter and Right Ctrl+Enter fullscreen stay available. The bezel is
//! present from the first frame so boot-time key combinations work, and
//! Right Ctrl+K shows or hides it. It is deliberately NOT a
//! [`super::overlay::SessionOverlay`]: the game never pauses and the
//! physical keyboard keeps reaching the guest while the bezel is shown.
//!
//! The key table mirrors `vk_x68k_keys` in the shared
//! `runtime/virtual_keyboard.h`: XF1-XF5 first and prominent, then
//! OPT.1/OPT.2 (click toggles a held modifier), BREAK, HELP, COPY, UNDO,
//! CLR, HOME, INS, DEL, ROLL UP/DOWN and the LED lock keys. Labels are
//! ASCII; the Japanese key names live in the table comments. Lock
//! highlighting is host-side state only: the guest LED state is not read
//! back, so the bezel never pretends to be in sync with it. The soft
//! reset combination Ctrl+OPT.1+DEL is deliberately not a bezel button.

use std::time::{Duration, Instant};

use common::{info, warn};
use gui::{Color, Rect, RectStyle, ui::UiContext};

use super::Session;
use crate::{config::AspectMode, host::Host};

/// The shortest time a clicked key stays down, so a short click still
/// registers with matrix-scanning games. Counted from the press, so
/// releasing a long-held XF key (jump/sword) is not delayed.
const MIN_PRESS: Duration = Duration::from_millis(100);

/// The narrowest side bar, in logical units, that holds a column of keys.
/// Below it (a 4:3 window, or a 4:3 fullscreen display) the bezel is not
/// drawn at all: Chang's rule is special keys only in the fullscreen
/// side bars, never a drawer covering the bottom of the 4:3 picture.
const MIN_BAR_WIDTH: f32 = 72.0;

/// The keys of one side bar.
const KEYS_PER_SIDE: usize = 12;

/// The bezel strip background: the Retro coffee side-bar fill, sRGB
/// 26, 17, 11, opaque. It matches the letterbox fill the present
/// layer paints beside the 4:3 picture (`LETTERBOX_FILL_SRGB` in
/// `sdl3_backend`), so the bars keep one color whether the bezel is
/// shown or hidden; only the key caps keep the theme colors.
const BEZEL_FILL: Color = Color::hex(0x1A110B);

/// What a bezel key does when clicked.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum KeyKind {
    /// Down on press, up on release (with the [`MIN_PRESS`] guarantee).
    Momentary,
    /// A click toggles the key held down (OPT.1/OPT.2).
    Modifier,
    /// Momentary, and the click toggles the host-side lock highlight.
    Lock,
}

/// One bezel key: its ASCII label, its X68000 scan code and its kind. The
/// Japanese name is in the comment of each row.
struct VkKey {
    label: &'static str,
    code: u8,
    kind: KeyKind,
    /// Drawn larger (XF1-XF5, which games repurpose as action buttons).
    prominent: bool,
}

const fn key(label: &'static str, code: u8, kind: KeyKind) -> VkKey {
    VkKey {
        label,
        code,
        kind,
        prominent: false,
    }
}

const fn prominent(label: &'static str, code: u8) -> VkKey {
    VkKey {
        label,
        code,
        kind: KeyKind::Momentary,
        prominent: true,
    }
}

/// The 24 bezel keys in table order: the first twelve fill the left bar
/// the rest the right bar.
/// The codes match `translate_host_key` of the X68000 machine (XF1 is the
/// host F11 position, HELP the Application position, and so on).
const KEYS: [VkKey; 24] = [
    prominent("XF1", 0x55),                   // XF1
    prominent("XF2", 0x56),                   // XF2
    prominent("XF3", 0x57),                   // XF3
    prominent("XF4", 0x58),                   // XF4
    prominent("XF5", 0x59),                   // XF5
    key("OPT.1", 0x72, KeyKind::Modifier),    // OPT.1
    key("OPT.2", 0x73, KeyKind::Modifier),    // OPT.2
    key("BREAK", 0x61, KeyKind::Momentary),   // BREAK
    key("HELP", 0x54, KeyKind::Momentary),    // HELP
    key("COPY", 0x62, KeyKind::Momentary),    // COPY
    key("UNDO", 0x3A, KeyKind::Momentary),    // UNDO
    key("CLR", 0x3F, KeyKind::Momentary),     // CLR
    key("HOME", 0x36, KeyKind::Momentary),    // HOME
    key("INS", 0x5E, KeyKind::Momentary),     // INS
    key("DEL", 0x37, KeyKind::Momentary),     // DEL
    key("ROLLup", 0x38, KeyKind::Momentary),  // ROLL UP (~= PageUp)
    key("ROLLdn", 0x39, KeyKind::Momentary),  // ROLL DOWN (~= PageDown)
    key("ZEN", 0x60, KeyKind::Lock),          // 全角
    key("HIRA", 0x5F, KeyKind::Lock),         // ひらがな
    key("KANA", 0x5A, KeyKind::Lock),         // かな
    key("ROMAJI", 0x5B, KeyKind::Lock),       // ローマ字
    key("CODE", 0x5C, KeyKind::Lock),         // コード入力
    key("KIGOU", 0x52, KeyKind::Lock),        // 記号入力
    key("TOUROKU", 0x53, KeyKind::Momentary), // 登録
];

/// One key event for the guest: a scan code and whether it goes down. The
/// session sends it with `push_keyboard_scancode`, setting the release
/// bit (`code | 0x80`) for a release.
type KeyAction = (u8, bool);

/// The state of the bezel of one session.
pub(super) struct VirtualKeyboard {
    /// The F2 per-game setting (`--virtual-keyboard on|off`).
    enabled: bool,
    /// Whether the bezel is shown (Right Ctrl+K). Starts shown when
    /// enabled, so boot-time combinations can be clicked.
    visible: bool,
    /// The momentary or lock key the mouse holds, and since when.
    pressed: Option<(usize, Instant)>,
    /// A released key whose up event waits for the [`MIN_PRESS`] deadline.
    pending_release: Option<(usize, Instant)>,
    /// Modifier keys toggled held, one bit per key index.
    held_mask: u32,
    /// Lock keys toggled on the host side, one bit per key index. This is
    /// not the guest LED state, which the engine cannot read back.
    lock_mask: u32,
    /// The key under the pointer, for the hover highlight.
    hover: Option<usize>,
    /// Whether the scene must be drawn again before the next frame.
    dirty: bool,
    /// Whether relative mouse capture is suspended because the bezel is
    /// shown, to be restored when it hides. The user's capture wish stays
    /// in `Session::mouse_captured`.
    pub(super) capture_suspended: bool,
    /// Whether the missing-GUI-font warning was already logged.
    gui_warned: bool,
    /// The bounds and aspect of the last drawn layout, to notice a window
    /// resize or a guest mode change.
    last_layout: Option<(u32, u32, u32)>,
}

impl VirtualKeyboard {
    /// A bezel for the F2 setting `enabled`, shown from the first frame
    /// when enabled.
    pub(super) fn new(enabled: bool) -> Self {
        Self {
            enabled,
            visible: enabled,
            pressed: None,
            pending_release: None,
            held_mask: 0,
            lock_mask: 0,
            hover: None,
            dirty: true,
            capture_suspended: false,
            gui_warned: false,
            last_layout: None,
        }
    }

    /// Whether the bezel is enabled and shown.
    fn shown(&self) -> bool {
        self.enabled && self.visible
    }

    /// Whether key `index` draws highlighted: pressed, held, waiting for
    /// its release deadline, or locked on the host side.
    fn is_active(&self, index: usize) -> bool {
        self.pressed.is_some_and(|(pressed, _)| pressed == index)
            || self
                .pending_release
                .is_some_and(|(pending, _)| pending == index)
            || self.held_mask & (1 << index) != 0
            || self.lock_mask & (1 << index) != 0
    }

    /// Presses key `index` at `now` and returns the guest key events.
    fn press(&mut self, index: usize, now: Instant) -> Vec<KeyAction> {
        self.dirty = true;
        let key = &KEYS[index];
        match key.kind {
            KeyKind::Modifier => {
                if self.held_mask & (1 << index) != 0 {
                    self.held_mask &= !(1 << index);
                    vec![(key.code, false)]
                } else {
                    self.held_mask |= 1 << index;
                    vec![(key.code, true)]
                }
            }
            KeyKind::Momentary | KeyKind::Lock => {
                if key.kind == KeyKind::Lock {
                    self.lock_mask ^= 1 << index;
                }
                let mut actions = Vec::new();
                // A re-press of the key whose release is still pending
                // keeps it down; a press of another key flushes the
                // pending release first so no key is left stuck.
                match self.pending_release.take() {
                    Some((pending, _)) if pending == index => {
                        self.pressed = Some((index, now));
                        return actions;
                    }
                    Some((pending, _)) => actions.push((KEYS[pending].code, false)),
                    None => {}
                }
                if let Some((pressed, _)) = self.pressed.take()
                    && pressed != index
                {
                    actions.push((KEYS[pressed].code, false));
                }
                self.pressed = Some((index, now));
                actions.push((key.code, true));
                actions
            }
        }
    }

    /// Releases the mouse-held key at `now`. A press shorter than
    /// [`MIN_PRESS`] keeps the key down until the deadline, which
    /// [`VirtualKeyboard::tick`] then releases.
    fn release_mouse(&mut self, now: Instant) -> Vec<KeyAction> {
        let Some((index, since)) = self.pressed.take() else {
            return Vec::new();
        };
        self.dirty = true;
        if now >= since + MIN_PRESS {
            vec![(KEYS[index].code, false)]
        } else {
            self.pending_release = Some((index, since + MIN_PRESS));
            Vec::new()
        }
    }

    /// Releases the pending key once its deadline passes.
    fn tick(&mut self, now: Instant) -> Vec<KeyAction> {
        match self.pending_release {
            Some((index, deadline)) if now >= deadline => {
                self.pending_release = None;
                self.dirty = true;
                vec![(KEYS[index].code, false)]
            }
            _ => Vec::new(),
        }
    }

    /// Releases the mouse-held and pending keys, keeping toggled
    /// modifiers held. Used when a modal overlay opens over the bezel,
    /// so a release that lands in the overlay cannot stick a key.
    fn release_momentary(&mut self) -> Vec<KeyAction> {
        let mut actions = Vec::new();
        if let Some((index, _)) = self.pressed.take() {
            actions.push((KEYS[index].code, false));
        }
        if let Some((index, _)) = self.pending_release.take() {
            actions.push((KEYS[index].code, false));
        }
        if !actions.is_empty() {
            self.dirty = true;
        }
        actions
    }

    /// Releases every key the bezel holds: the mouse-held key, the
    /// pending release and the toggled modifiers. The host-side lock
    /// highlight stays, as on PC-98: the guest lock state it mirrors did
    /// not change. Used when the bezel hides and when focus is lost.
    fn release_all(&mut self) -> Vec<KeyAction> {
        let mut actions = self.release_momentary();
        for (index, key) in KEYS.iter().enumerate() {
            if self.held_mask & (1 << index) != 0 {
                actions.push((key.code, false));
            }
        }
        self.held_mask = 0;
        self.hover = None;
        self.dirty = true;
        actions
    }

    /// Forgets every host-side state after a hard reset: the new machine
    /// has no bezel key down and its lock state is unknown.
    fn reset(&mut self) {
        self.pressed = None;
        self.pending_release = None;
        self.held_mask = 0;
        self.lock_mask = 0;
        self.hover = None;
        self.dirty = true;
    }
}

/// The bezel geometry for one window size: the game rectangle and the
/// key rectangles. All in logical units, the units of the GUI scene.
pub(super) struct VkLayout {
    /// The letterboxed game picture. The bezel never covers it.
    game: Rect,
    /// The rectangle of each key, in table order. Empty (zero-sized)
    /// when there are no side bars to hold them.
    rects: [Rect; KEYS.len()],
    /// Whether the side bars are wide enough to hold the keys. False in
    /// a 4:3 window or on a 4:3 display: the bezel stays hidden there
    /// instead of covering the picture with a bottom drawer.
    has_side_bars: bool,
    /// The whole target in logical units.
    bounds: (f32, f32),
}

/// Lays the bezel out in a target of `width` x `height` logical units
/// around a game picture of aspect ratio `aspect` (width / height). At
/// 1920x1080 with the 4:3 mode the game is 1440x1080 and each bar is
/// 240 wide. When a bar would be narrower than [`MIN_BAR_WIDTH`] (a 4:3
/// window), there are no key rectangles and the bezel is not drawn.
fn layout(width: f32, height: f32, aspect: f32) -> VkLayout {
    let aspect = if aspect.is_finite() && aspect > 0.0 {
        aspect
    } else {
        4.0 / 3.0
    };
    let game_width = width.min(height * aspect);
    let game_height = game_width / aspect;
    let game = Rect::new(
        (width - game_width) / 2.0,
        (height - game_height) / 2.0,
        game_width,
        game_height,
    );
    let mut rects = [Rect::default(); KEYS.len()];
    let bar = game.x;
    let has_side_bars = bar >= MIN_BAR_WIDTH;
    if has_side_bars {
        for (index, rect) in rects.iter_mut().enumerate() {
            let side = index / KEYS_PER_SIDE;
            let row = index % KEYS_PER_SIDE;
            // Prominent keys (XF1-XF5) get taller rows.
            let weight = |i: usize| if KEYS[i].prominent { 1.6 } else { 1.0 };
            let first = side * KEYS_PER_SIDE;
            let total: f32 = (first..first + KEYS_PER_SIDE).map(weight).sum();
            let before: f32 = (first..first + row).map(weight).sum();
            let unit = game.height / total;
            let x = if side == 0 {
                4.0
            } else {
                game.x + game.width + 4.0
            };
            *rect = Rect::new(
                x,
                game.y + before * unit + 2.0,
                bar - 8.0,
                weight(index) * unit - 4.0,
            );
        }
    }
    VkLayout {
        game,
        rects,
        has_side_bars,
        bounds: (width, height),
    }
}

impl VkLayout {
    /// The key at logical point `(x, y)`, if any.
    fn hit(&self, x: f32, y: f32) -> Option<usize> {
        self.rects.iter().position(|rect| rect.contains(x, y))
    }

    /// Whether logical point `(x, y)` is bezel territory: outside the
    /// game picture, when side bars exist. Clicks there are consumed
    /// and never forwarded to the guest mouse. Without side bars
    /// nothing is bezel territory and every click reaches the guest.
    fn in_bezel(&self, x: f32, y: f32) -> bool {
        self.has_side_bars && !self.game.contains(x, y)
    }
}

/// Draws the bezel of `keyboard` in `layout` into the pass of `context`.
/// Plain rectangles and labels, no widgets: the bezel takes no focus and
/// a press sends its key at once, which the click-on-release button
/// widget cannot do.
fn draw(context: &mut UiContext, layout: &VkLayout, keyboard: &VirtualKeyboard) {
    let theme = context.theme;
    let (width, height) = layout.bounds;
    let panel = BEZEL_FILL;
    // The caller only draws with side bars; the panels are the solid
    // side bars beside the centered 4:3 picture.
    context.fill(Rect::new(0.0, 0.0, layout.game.x, height), panel);
    let right = layout.game.x + layout.game.width;
    context.fill(Rect::new(right, 0.0, width - right, height), panel);
    if layout.game.y > 0.0 {
        context.fill(Rect::new(0.0, 0.0, width, layout.game.y), panel);
        let bottom = layout.game.y + layout.game.height;
        context.fill(Rect::new(0.0, bottom, width, height - bottom), panel);
    }
    for (index, key) in KEYS.iter().enumerate() {
        let rect = layout.rects[index];
        let active = keyboard.is_active(index);
        let fill = if active {
            theme.colors.accent
        } else if keyboard.hover == Some(index) {
            theme.colors.control_hover
        } else {
            theme.colors.control
        };
        context.rect(
            rect,
            &RectStyle::filled(fill, theme.radius).with_stroke(1.0, theme.colors.control_edge),
        );
        let mut style = theme.body();
        if active {
            style = style.with_color(theme.colors.accent_text);
        }
        if key.prominent {
            style = style.with_size(theme.text_size * 1.5);
        }
        // Shrink a long label (TOUROKU in a narrow bar) to fit.
        while style.size > 9.0 && context.measure(&style, key.label) > rect.width - 8.0 {
            style = style.with_size(style.size - 1.0);
        }
        context.text_centered(rect, &style, key.label);
    }
}

impl Session {
    /// Whether the bezel is shown and can draw. Without the GUI font
    /// there is no scene to draw into, so the bezel stays hidden and the
    /// physical keyboard is the only input. Without side bars (a 4:3
    /// window) it also stays hidden: the keys live only in the
    /// fullscreen side bars and never cover the picture.
    pub(crate) fn virtual_keyboard_shown(&self, host: &Host) -> bool {
        self.virtual_keyboard.shown()
            && host.gui.is_some()
            && self.virtual_keyboard_layout(host).has_side_bars
    }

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

    /// The bezel layout for the current window, in logical units.
    fn virtual_keyboard_layout(&self, host: &Host) -> VkLayout {
        let (pixels_w, pixels_h) = host.window.size_in_pixels();
        let scale = host.window.display_scale();
        let scale = if scale.is_finite() && scale > 0.0 {
            scale
        } else {
            1.0
        };
        layout(
            pixels_w as f32 / scale,
            pixels_h as f32 / scale,
            self.display_aspect(),
        )
    }

    /// A window-coordinate point in logical units, the units of the
    /// layout. Matches the conversion of the GUI host: window
    /// coordinates times pixel density over display scale.
    fn logical_point(&self, host: &Host, x: f32, y: f32) -> (f32, f32) {
        let density = host.window.pixel_density();
        let scale = host.window.display_scale();
        let factor = if density.is_finite() && density > 0.0 && scale.is_finite() && scale > 0.0 {
            density / scale
        } else {
            1.0
        };
        (x * factor, y * factor)
    }

    /// Sends bezel key events to the guest.
    fn send_virtual_keys(&mut self, actions: Vec<KeyAction>) {
        for (code, down) in actions {
            self.machine
                .push_keyboard_scancode(if down { code } else { code | 0x80 });
        }
    }

    /// Shows or hides the bezel (Right Ctrl+K). Hiding releases every
    /// key the bezel holds and restores a suspended mouse capture;
    /// showing suspends relative mouse capture so the OS cursor can
    /// click the bezel, and releases the guest mouse buttons so bezel
    /// clicks never reach the guest.
    pub(super) fn toggle_virtual_keyboard(&mut self, host: &mut Host) {
        if !self.virtual_keyboard.enabled {
            info!(
                "Virtual keyboard is off for this game (F2 per-game setting); \
                 Right Ctrl+K does nothing"
            );
            return;
        }
        if self.virtual_keyboard.visible {
            self.virtual_keyboard.visible = false;
            let actions = self.virtual_keyboard.release_all();
            self.send_virtual_keys(actions);
            if self.virtual_keyboard.capture_suspended {
                self.virtual_keyboard.capture_suspended = false;
                if self.mouse_captured
                    && let Err(error) = host.window.set_relative_mouse_mode(true)
                {
                    warn!("Failed to restore the relative mouse mode: {error}");
                }
            }
            info!("Virtual keyboard hidden");
        } else {
            self.virtual_keyboard.visible = true;
            self.virtual_keyboard.dirty = true;
            if self.virtual_keyboard_layout(host).has_side_bars {
                self.suspend_mouse_capture_for_bezel(host);
            }
            info!("Virtual keyboard shown (cheats disabled)");
        }
    }

    /// Suspends relative mouse capture while the bezel is shown, so the
    /// OS cursor is visible over the bars. The capture wish stays in
    /// `mouse_captured` and is restored when the bezel hides. A user who
    /// captures again with Right Ctrl+M while the bezel is shown gets
    /// the guest mouse back and clicks stop reaching the bezel until
    /// the capture is released or the bezel is shown again.
    fn suspend_mouse_capture_for_bezel(&mut self, host: &Host) {
        if !self.mouse_captured || self.virtual_keyboard.capture_suspended {
            return;
        }
        match host.window.set_relative_mouse_mode(false) {
            Ok(()) => {
                self.virtual_keyboard.capture_suspended = true;
                self.release_mouse_buttons();
            }
            Err(error) => warn!("Failed to release the relative mouse mode: {error}"),
        }
    }

    /// One frame of the bezel, called beside `update_overlay` while the
    /// game runs: fires a due pending release and redraws the scene
    /// when something changed. Never pauses the emulation and never
    /// touches the physical keyboard path. While a modal overlay is
    /// open the overlay owns the scene, so only the release tick runs.
    pub(crate) fn update_virtual_keyboard(&mut self, host: &mut Host) {
        let actions = self.virtual_keyboard.tick(Instant::now());
        self.send_virtual_keys(actions);
        if !self.virtual_keyboard.shown() || self.overlay.is_some() {
            return;
        }
        if host.gui.is_none() {
            if !self.virtual_keyboard.gui_warned {
                self.virtual_keyboard.gui_warned = true;
                warn!(
                    "The virtual keyboard cannot draw because the GUI font did not load; \
                     the bezel stays hidden"
                );
            }
            return;
        }
        let layout = self.virtual_keyboard_layout(host);
        if !layout.has_side_bars {
            // 4:3 window: no side bars, no bezel over the picture.
            // Keep the dirty flag so the first frame with bars (going
            // fullscreen) draws at once; render_session_frame passes no
            // overlay while virtual_keyboard_shown is false, so no stale
            // bezel scene can linger either.
            return;
        }
        let key = (
            layout.bounds.0 as u32,
            layout.bounds.1 as u32,
            self.display_aspect().to_bits(),
        );
        if self.virtual_keyboard.last_layout != Some(key) {
            self.virtual_keyboard.last_layout = Some(key);
            self.virtual_keyboard.dirty = true;
        }
        if !self.virtual_keyboard.dirty {
            return;
        }
        self.virtual_keyboard.dirty = false;
        host.update_gui_window();
        let keyboard = &self.virtual_keyboard;
        if let Some(gui) = host.gui.as_mut() {
            gui.pass(|context| draw(context, &layout, keyboard));
        }
    }

    /// Marks the bezel scene stale, for example after a modal overlay
    /// overwrote it or the window changed size.
    pub(crate) fn virtual_keyboard_mark_dirty(&mut self) {
        self.virtual_keyboard.dirty = true;
        self.virtual_keyboard.last_layout = None;
    }

    /// Releases the mouse-held bezel key before a modal overlay opens.
    pub(super) fn virtual_keyboard_release_momentary(&mut self) {
        let actions = self.virtual_keyboard.release_momentary();
        self.send_virtual_keys(actions);
    }

    /// Releases every bezel key, for a lost window focus.
    pub(super) fn virtual_keyboard_release_all(&mut self) {
        let actions = self.virtual_keyboard.release_all();
        self.send_virtual_keys(actions);
    }

    /// Forgets the bezel host state after a hard reset. The bezel stays
    /// shown when enabled, so boot combinations work on the new machine.
    pub(super) fn virtual_keyboard_reset(&mut self) {
        self.virtual_keyboard.reset();
    }

    /// Handles pointer motion over the bezel. Returns whether the motion
    /// is bezel territory and must not reach the guest mouse. While the
    /// mouse is captured the absolute position is meaningless and the
    /// motion belongs to the guest.
    pub(super) fn virtual_keyboard_mouse_motion(&mut self, x: f32, y: f32, host: &Host) -> bool {
        if !self.virtual_keyboard_shown(host) || self.mouse_capture_active() {
            return false;
        }
        let (x, y) = self.logical_point(host, x, y);
        let layout = self.virtual_keyboard_layout(host);
        let hover = layout.hit(x, y);
        if hover != self.virtual_keyboard.hover {
            self.virtual_keyboard.hover = hover;
            self.virtual_keyboard.dirty = true;
        }
        layout.in_bezel(x, y)
    }

    /// Handles a left-button press or release at window point `(x, y)`.
    /// Returns whether the click is consumed by the bezel and must not
    /// reach the guest mouse.
    pub(super) fn virtual_keyboard_mouse_button(
        &mut self,
        x: f32,
        y: f32,
        pressed: bool,
        host: &Host,
    ) -> bool {
        if !self.virtual_keyboard_shown(host) {
            return false;
        }
        if self.mouse_capture_active() {
            return false;
        }
        let (x, y) = self.logical_point(host, x, y);
        let layout = self.virtual_keyboard_layout(host);
        if pressed {
            match layout.hit(x, y) {
                Some(index) => {
                    // Bezel clicks never reach the guest mouse.
                    self.release_mouse_buttons();
                    let actions = self.virtual_keyboard.press(index, Instant::now());
                    self.send_virtual_keys(actions);
                    true
                }
                None => layout.in_bezel(x, y),
            }
        } else if self.virtual_keyboard.pressed.is_some() {
            let actions = self.virtual_keyboard.release_mouse(Instant::now());
            self.send_virtual_keys(actions);
            true
        } else {
            layout.in_bezel(x, y)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn keyboard() -> VirtualKeyboard {
        VirtualKeyboard::new(true)
    }

    #[test]
    fn the_table_mirrors_the_shared_x68k_keys() {
        assert_eq!(KEYS.len(), 24);
        let codes: Vec<u8> = KEYS.iter().map(|key| key.code).collect();
        assert_eq!(
            codes,
            [
                0x55, 0x56, 0x57, 0x58, 0x59, // XF1-XF5
                0x72, 0x73, 0x61, 0x54, 0x62, 0x3A, 0x3F, // OPT.1..CLR
                0x36, 0x5E, 0x37, 0x38, 0x39, // HOME..ROLLdn
                0x60, 0x5F, 0x5A, 0x5B, 0x5C, 0x52, 0x53, // ZEN..TOUROKU
            ]
        );
        assert!(KEYS[..5].iter().all(|key| key.prominent));
        assert!(KEYS[5..].iter().all(|key| !key.prominent));
    }

    #[test]
    fn a_short_click_is_held_for_the_minimum_press() {
        let mut keyboard = keyboard();
        let start = Instant::now();
        assert_eq!(keyboard.press(0, start), [(0x55, true)]); // XF1 down
        // Released after 10 ms: no up event yet.
        assert!(
            keyboard
                .release_mouse(start + Duration::from_millis(10))
                .is_empty()
        );
        assert!(keyboard.is_active(0));
        // The deadline is 100 ms after the press, not after the release.
        assert!(keyboard.tick(start + Duration::from_millis(99)).is_empty());
        assert_eq!(
            keyboard.tick(start + Duration::from_millis(100)),
            [(0x55, false)]
        );
        assert!(!keyboard.is_active(0));
    }

    #[test]
    fn a_long_hold_releases_at_once() {
        let mut keyboard = keyboard();
        let start = Instant::now();
        keyboard.press(1, start); // XF2
        assert_eq!(
            keyboard.release_mouse(start + Duration::from_millis(500)),
            [(0x56, false)]
        );
    }

    #[test]
    fn modifiers_toggle_held_and_locks_toggle_the_highlight() {
        let mut keyboard = keyboard();
        let now = Instant::now();
        assert_eq!(keyboard.press(5, now), [(0x72, true)]); // OPT.1 held
        assert!(keyboard.is_active(5));
        assert_eq!(keyboard.press(5, now), [(0x72, false)]);
        assert!(!keyboard.is_active(5));

        assert_eq!(keyboard.press(19, now), [(0x5A, true)]); // KANA
        keyboard.release_mouse(now + MIN_PRESS);
        assert!(keyboard.is_active(19), "the host lock highlight stays");
        keyboard.press(19, now + MIN_PRESS);
        keyboard.release_mouse(now + MIN_PRESS * 2);
        assert!(!keyboard.is_active(19));
    }

    #[test]
    fn hiding_releases_pressed_pending_and_held_keys_but_keeps_locks() {
        let mut keyboard = keyboard();
        let now = Instant::now();
        keyboard.press(5, now); // OPT.1 held
        keyboard.press(19, now); // KANA lock on
        keyboard.release_mouse(now + MIN_PRESS);
        keyboard.press(0, now); // XF1 held by the mouse
        let actions = keyboard.release_all();
        assert!(actions.contains(&(0x55, false)), "{actions:?}");
        assert!(actions.contains(&(0x72, false)), "{actions:?}");
        assert!(keyboard.is_active(19), "the lock highlight stays");
        assert!(!keyboard.is_active(0));
        assert!(!keyboard.is_active(5));
    }

    #[test]
    fn a_repress_before_the_deadline_keeps_the_key_down() {
        let mut keyboard = keyboard();
        let start = Instant::now();
        keyboard.press(0, start);
        keyboard.release_mouse(start + Duration::from_millis(10));
        // Pressed again at 50 ms: still down, no new down event.
        assert!(
            keyboard
                .press(0, start + Duration::from_millis(50))
                .is_empty()
        );
        assert_eq!(
            keyboard.release_mouse(start + Duration::from_millis(200)),
            [(0x55, false)]
        );
    }

    #[test]
    fn pressing_another_key_flushes_the_pending_release() {
        let mut keyboard = keyboard();
        let start = Instant::now();
        keyboard.press(0, start);
        keyboard.release_mouse(start + Duration::from_millis(10));
        let actions = keyboard.press(1, start + Duration::from_millis(20));
        assert_eq!(actions, [(0x55, false), (0x56, true)]);
    }

    #[test]
    fn fullscreen_1920x1080_gives_240_pixel_bars_around_a_1440_game() {
        let layout = layout(1920.0, 1080.0, 4.0 / 3.0);
        assert!(layout.has_side_bars);
        assert_eq!(layout.game, Rect::new(240.0, 0.0, 1440.0, 1080.0));
        // XF1 is the top of the left bar, HOME the top of the right bar.
        assert_eq!(layout.hit(120.0, 10.0), Some(0));
        assert_eq!(layout.hit(1800.0, 10.0), Some(12));
        // The game picture itself is not bezel territory.
        assert_eq!(layout.hit(960.0, 540.0), None);
        assert!(!layout.in_bezel(960.0, 540.0));
        assert!(layout.in_bezel(120.0, 540.0));
        // Prominent XF rows are taller than the other left rows.
        assert!(layout.rects[0].height > layout.rects[5].height);
        // No key rectangle covers the game.
        for rect in layout.rects {
            assert!(
                rect.x + rect.width <= layout.game.x || rect.x >= layout.game.x + layout.game.width
            );
        }
    }

    #[test]
    fn a_4_by_3_window_has_no_bezel_over_the_picture() {
        // Chang's rule: special keys only in the fullscreen side bars.
        // A 4:3 window shows the full picture; no bottom drawer covers
        // it and no click is bezel territory.
        let windowed = layout(1280.0, 960.0, 4.0 / 3.0);
        assert!(!windowed.has_side_bars);
        assert_eq!(windowed.game, Rect::new(0.0, 0.0, 1280.0, 960.0));
        assert_eq!(windowed.hit(10.0, 960.0 - 10.0), None);
        assert!(!windowed.in_bezel(640.0, 960.0 - 10.0));
        assert!(!windowed.in_bezel(640.0, 400.0));
        // A 4:3 fullscreen display is the same: no bars, no bezel.
        let fullscreen = layout(1600.0, 1200.0, 4.0 / 3.0);
        assert!(!fullscreen.has_side_bars);
        assert_eq!(fullscreen.game, Rect::new(0.0, 0.0, 1600.0, 1200.0));
    }

    #[test]
    fn the_bezel_strip_is_the_retro_coffee_side_bar_fill() {
        // sRGB 26, 17, 11 opaque, matching the present layer's
        // letterbox fill so shown/hidden bars share one color.
        assert_eq!(BEZEL_FILL, Color::rgba(26, 17, 11, 255));
    }

    #[test]
    fn the_bezel_starts_shown_only_when_enabled() {
        assert!(VirtualKeyboard::new(true).shown());
        assert!(!VirtualKeyboard::new(false).shown());
    }
}
