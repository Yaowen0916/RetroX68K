//! The Ctrl+Tab shell menu of a running game (RetroX68K, Chang 2026-12-20):
//! VIDEO / SOUND / CONTROL / DISK / CHEAT in English, adjusted in game
//! like the AFWin shell of Flight. The menu pauses the game (the
//! overlay does), every row changes something real at once, and Ctrl+Tab or
//! Esc closes it. The disk state lives on the DISK page inside the
//! shell, so swapping needs no second window: when the guest waits
//! for another disk, the shell opens by itself on the DISK page.
//!
//! F11 reaches the guest as the X68000 XF1 key, untouched: some games
//! use it, so the shell opens with Ctrl+Tab instead (Chang 2026-12-20).
//! The CHEAT page also has a "Send XF1 to Game" row.
//!
//! VIDEO rows are live for this session; the permanent defaults stay in
//! the launcher F2 settings, which pass them on every launch. SOUND and
//! CONTROL rows are also written to `retrox68k-shell.ini` beside the
//! engine executable by the session, so they survive the next launch.

use std::convert::Infallible;

use gui::{
    Rect,
    component::{Component, Layer, Status, Update},
    ui::{
        Align, Navigation, NavigationSet, Tab, Truncation, UiContext, UiId, label, modal_in,
        tab_bar,
    },
};

/// The size of the shell panel in logical units. The CONTROL page is the
/// tallest: header, tab bar, four adjustable rows, the mapping table and
/// the footer fit the smallest 4:3 session window (800x600).
const PANEL_SIZE: (f32, f32) = (620.0, 560.0);

/// The id of the modal layer of the shell.
const SHELL_LAYER_ID: &str = "shell";

/// The id of the tab bar.
const TABS_ID: &str = "shell-tabs";

/// The id of the row list.
const ROWS_ID: &str = "shell-rows";

/// The navigation events the row list handles itself.
const ROW_KEYS: NavigationSet = NavigationSet::of(&[
    Navigation::Up,
    Navigation::Down,
    Navigation::Left,
    Navigation::Right,
    Navigation::PageUp,
    Navigation::PageDown,
    Navigation::Home,
    Navigation::End,
]);

/// The pages of the shell, in tab order.
pub(crate) const SHELL_TABS: [&str; 5] = ["VIDEO", "SOUND", "CONTROL", "DISK", "CHEAT"];

/// The index of the DISK page in [`SHELL_TABS`].
pub(crate) const TAB_DISK: usize = 3;

/// The index of the CHEAT page in [`SHELL_TABS`].
pub(crate) const TAB_CHEAT: usize = 4;

/// One floppy drive as the DISK page shows it. The session builds
/// this from its swap list when the shell opens and refreshes it
/// after every next/eject, so the page never shows a stale disk.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(crate) struct ShellDrive {
    /// The file name of the mounted disk, or `None` when empty.
    pub current: Option<String>,
    /// The file name the Next Disk row would insert, or `None` when
    /// the list has nothing else to offer.
    pub next: Option<String>,
    /// The position of the mounted disk in the swap list.
    pub index: Option<usize>,
    /// How many disks the swap list holds.
    pub total: usize,
}

/// The two floppy drives of the DISK page (FD1, FD2).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(crate) struct ShellDisks {
    /// FD1 and FD2, in drive order.
    pub drives: [ShellDrive; 2],
}

/// The adjustable values of the shell. The session builds this from its
/// live state when the shell opens and applies every change at once.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct ShellSettings {
    /// The CRT effect is on.
    pub crt: bool,
    /// The scaling method: 0 nearest (Original), 1 bilinear, 2 pixelart.
    pub scaling: usize,
    /// CRT scanline strength in percent, 0..=100.
    pub crt_scan: u32,
    /// CRT curvature in percent, 0..=100.
    pub crt_curve: u32,
    /// The CRT phosphor mask is on.
    pub crt_mask: bool,
    /// The CRT glow is on.
    pub crt_glow: bool,
    /// The CRT vignette is on.
    pub crt_vignette: bool,
    /// The window is fullscreen.
    pub fullscreen: bool,
    /// The FM/ADPCM volume in percent, 0..=100. External MIDI level is
    /// set on the sound module itself, not here.
    pub volume: u32,
    /// The FM/ADPCM output is muted (the volume value is kept).
    pub mute: bool,
    /// The gamepad left-stick deadzone in percent, 5..=60.
    pub deadzone: u32,
    /// The A and B pad buttons are swapped (trigger 2 / trigger 1).
    pub swap_ab: bool,
    /// The keyboard fallback (arrows + Z/X) feeds player 1 when no
    /// gamepad is connected.
    pub keyboard_fallback: bool,
    /// The relative mouse is captured for mouse games.
    pub mouse_capture: bool,
}

impl Default for ShellSettings {
    fn default() -> Self {
        Self {
            crt: true,
            scaling: 2,
            crt_scan: 60,
            crt_curve: 30,
            crt_mask: true,
            crt_glow: true,
            crt_vignette: true,
            fullscreen: false,
            volume: 100,
            mute: false,
            deadzone: 50,
            swap_ab: false,
            keyboard_fallback: true,
            mouse_capture: false,
        }
    }
}

/// What the shell asks the session to do while it stays open, or as it
/// closes. `Changed` carries the whole settings value, so the session
/// applies image, sound and control in one place.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum ShellEffect {
    /// A row changed; apply these settings now.
    Changed(ShellSettings),
    /// Capture the quick save and stay in the shell.
    QuickSave,
    /// Restore the quick save and close the shell.
    QuickLoad,
    /// Insert the next disk of floppy drive 0/1. The shell stays
    /// open until the session reports the swap took; a successful
    /// swap closes it and the game resumes.
    NextDisk(usize),
    /// Eject floppy drive 0/1 and stay in the shell, so the player
    /// sees the drive go empty.
    EjectDisk(usize),
    /// Send the XF1 key to the game and close the shell.
    SendXf1,
    /// Hard reset the machine and close the shell.
    HardReset,
}

/// A request of the user to the shell.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum ShellMessage {
    /// The close button or Esc closes the shell.
    Close,
    /// A row value changed in the view; report the new settings.
    Changed,
    /// A CHEAT page action row was activated.
    Action(ShellEffect),
}

/// The state of the open shell menu.
pub(crate) struct ShellOverlay {
    /// The values being adjusted.
    settings: ShellSettings,
    /// The floppy state of the DISK page.
    disks: ShellDisks,
    /// The drive the guest is waiting for, when the shell opened by
    /// itself for a swap. Closing the shell then dismisses the swap
    /// prompt (the session clears the automatic pause).
    swap_drive: Option<usize>,
    /// The selected page, an index into [`SHELL_TABS`].
    tab: usize,
    /// The selected row of the current page.
    selected: usize,
    /// The message buffer.
    messages: Vec<ShellMessage>,
}

impl ShellOverlay {
    /// The shell over the game with `settings` as its starting
    /// values and `disks` as the DISK page state.
    pub(crate) fn new(settings: ShellSettings, disks: ShellDisks) -> Self {
        Self {
            settings,
            disks,
            swap_drive: None,
            tab: 0,
            selected: 0,
            messages: Vec::new(),
        }
    }

    /// The shell opened by itself for a swap: the DISK page, with
    /// the Next Disk row of `drive` selected.
    pub(crate) fn new_for_swap(settings: ShellSettings, disks: ShellDisks, drive: usize) -> Self {
        let mut shell = Self::new(settings, disks);
        shell.tab = TAB_DISK;
        shell.selected = drive.min(1) * 2;
        shell.swap_drive = Some(drive.min(1));
        shell
    }

    /// Refreshes the DISK page after a next/eject.
    pub(crate) fn set_disks(&mut self, disks: ShellDisks) {
        self.disks = disks;
    }

    /// The drive this shell auto-opened for, if any.
    pub(crate) fn swap_drive(&self) -> Option<usize> {
        self.swap_drive
    }

    /// The number of adjustable rows of page `tab`.
    fn row_count(tab: usize) -> usize {
        match tab {
            0 => 8, // VIDEO
            1 => 2, // SOUND
            2 => 4, // CONTROL
            3 => 4, // DISK actions (Next/Eject per drive)
            _ => 4, // CHEAT actions
        }
    }

    /// The label of row `row` of page `tab`.
    fn row_label(tab: usize, row: usize) -> &'static str {
        match (tab, row) {
            (0, 0) => "CRT Effect",
            (0, 1) => "Scaling",
            (0, 2) => "CRT Scanline",
            (0, 3) => "CRT Curvature",
            (0, 4) => "CRT Mask",
            (0, 5) => "CRT Glow",
            (0, 6) => "CRT Vignette",
            (0, _) => "Fullscreen",
            (1, 0) => "Volume (FM/ADPCM)",
            (1, _) => "Mute",
            (2, 0) => "Stick Deadzone",
            (2, 1) => "Swap A/B Buttons",
            (2, 2) => "Keyboard Fallback",
            (2, _) => "Mouse Capture",
            (3, 0) => "FD1 Next Disk",
            (3, 1) => "FD1 Eject",
            (3, 2) => "FD2 Next Disk",
            (3, _) => "FD2 Eject",
            (_, 0) => "Quick Save",
            (_, 1) => "Quick Load",
            (_, 2) => "Send XF1 to Game",
            _ => "Hard Reset",
        }
    }

    /// The value text of row `row` of page `tab`.
    fn row_value(&self, tab: usize, row: usize) -> String {
        let s = &self.settings;
        let on_off = |value: bool| if value { "On" } else { "Off" }.to_string();
        match (tab, row) {
            (0, 0) => on_off(s.crt),
            (0, 1) => ["Original", "Bilinear", "Pixelart"][s.scaling.min(2)].to_string(),
            (0, 2) => format!("{}%", s.crt_scan),
            (0, 3) => format!("{}%", s.crt_curve),
            (0, 4) => on_off(s.crt_mask),
            (0, 5) => on_off(s.crt_glow),
            (0, 6) => on_off(s.crt_vignette),
            (0, _) => on_off(s.fullscreen),
            (1, 0) => format!("{}%", s.volume),
            (1, _) => on_off(s.mute),
            (2, 0) => format!("{}%", s.deadzone),
            (2, 1) => on_off(s.swap_ab),
            (2, 2) => on_off(s.keyboard_fallback),
            (2, _) => on_off(s.mouse_capture),
            (3, 0) | (3, 2) => {
                let drive = &self.disks.drives[row / 2];
                match &drive.next {
                    Some(name) => name.clone(),
                    None if drive.total == 0 => "No disks in list".to_string(),
                    None => "No next disk".to_string(),
                }
            }
            // Eject rows never show the disk name (Chang
            // 2026-12-20): the DISK notes below already name the
            // mounted disk, and the row only needs its action.
            (3, _) => {
                if self.disks.drives[row / 2].current.is_some() {
                    "Enter".to_string()
                } else {
                    "Empty".to_string()
                }
            }
            _ => "Enter".to_string(),
        }
    }

    /// Adjusts row `row` of page `tab` by `direction` (-1 or +1).
    /// Returns whether a value changed. DISK and CHEAT rows are
    /// actions and do not adjust; activating them is
    /// [`ShellOverlay::activate`].
    fn adjust(&mut self, tab: usize, row: usize, direction: i32) -> bool {
        let s = &mut self.settings;
        let before = *s;
        let percent = |value: &mut u32, step: u32, low: u32, high: u32| {
            *value = if direction > 0 {
                (*value + step).min(high)
            } else {
                value.saturating_sub(step).max(low)
            };
        };
        match (tab, row) {
            (0, 0) => s.crt = !s.crt,
            (0, 1) => {
                s.scaling = (s.scaling as i32 + direction).rem_euclid(3) as usize;
            }
            (0, 2) => percent(&mut s.crt_scan, 10, 0, 100),
            (0, 3) => percent(&mut s.crt_curve, 5, 0, 100),
            (0, 4) => s.crt_mask = !s.crt_mask,
            (0, 5) => s.crt_glow = !s.crt_glow,
            (0, 6) => s.crt_vignette = !s.crt_vignette,
            (0, 7) => s.fullscreen = !s.fullscreen,
            (1, 0) => percent(&mut s.volume, 5, 0, 100),
            (1, 1) => s.mute = !s.mute,
            (2, 0) => percent(&mut s.deadzone, 5, 5, 60),
            (2, 1) => s.swap_ab = !s.swap_ab,
            (2, 2) => s.keyboard_fallback = !s.keyboard_fallback,
            (2, 3) => s.mouse_capture = !s.mouse_capture,
            _ => {}
        }
        *s != before
    }

    /// The effect of activating row `row` of page `tab` with Enter or a
    /// click, or `None` for a plain value row (Enter adjusts it +1).
    fn activate(tab: usize, row: usize) -> Option<ShellEffect> {
        match (tab, row) {
            (TAB_DISK, 0) => Some(ShellEffect::NextDisk(0)),
            (TAB_DISK, 1) => Some(ShellEffect::EjectDisk(0)),
            (TAB_DISK, 2) => Some(ShellEffect::NextDisk(1)),
            (TAB_DISK, _) => Some(ShellEffect::EjectDisk(1)),
            (TAB_CHEAT, 0) => Some(ShellEffect::QuickSave),
            (TAB_CHEAT, 1) => Some(ShellEffect::QuickLoad),
            (TAB_CHEAT, 2) => Some(ShellEffect::SendXf1),
            (TAB_CHEAT, _) => Some(ShellEffect::HardReset),
            _ => None,
        }
    }

    /// The note lines under the rows of page `tab`: the mapping
    /// table on CONTROL, the live disk state on DISK, the cheat
    /// state on CHEAT, and where the permanent defaults live on
    /// VIDEO and SOUND.
    fn note_lines(&self, tab: usize) -> Vec<String> {
        let lines: &[&str] = match tab {
            0 => &[
                "Live for this session. Permanent defaults: launcher F2.",
                "Alt+Enter also toggles fullscreen.",
            ],
            1 => &[
                "Volume and mute are saved for the next launch.",
                "External MIDI level is set on the sound module (SC-8850).",
            ],
            2 => &[
                "Pad: D-Pad / left stick = direction",
                "Pad: A = Button 1, B = Button 2 (Swap A/B exchanges them)",
                "Pad: X / Y / LB / RB = 6-button C / X / Y / Z, Start / Back = Run / Select",
                "Keyboard: arrows = direction, Z = Button 1, X = Button 2",
                "Keyboard: C / V / B / N = C / X / Y / Z, Space / Enter = Run / Select",
                "Ctrl+Tab = this menu. F11 = XF1 (game key). Right Ctrl+H = hotkeys.",
            ],
            TAB_DISK => return self.disk_note_lines(),
            _ => &[
                "No built-in cheat codes for X68000 yet; nothing here fakes one.",
                "Known in-game code: Dracula sound menu XF1+G = hidden GM mode.",
                "Hold F11 and press G, or use Send XF1 above.",
                "Quick save is kept in memory only and is lost on exit.",
            ],
        };
        lines.iter().map(|line| line.to_string()).collect()
    }

    /// The DISK note lines: which drive the game is waiting for
    /// (when the shell opened by itself), then one line per drive
    /// with the mounted disk, its place in the list and the next
    /// disk, so long file names still read in full width.
    fn disk_note_lines(&self) -> Vec<String> {
        let mut lines = Vec::new();
        if let Some(drive) = self.swap_drive {
            lines.push(format!(
                "FD{} needs the next disk. Enter inserts it and the game resumes.",
                drive + 1
            ));
        }
        for (number, drive) in self.disks.drives.iter().enumerate() {
            let current = match (&drive.current, drive.index) {
                (Some(name), Some(index)) => {
                    format!("{name} ({}/{})", index + 1, drive.total)
                }
                (Some(name), None) => name.clone(),
                (None, _) if drive.total == 0 => "Empty (no disks in list)".to_string(),
                (None, _) => format!("Empty (list of {})", drive.total),
            };
            let next = drive.next.as_deref().unwrap_or("-");
            lines.push(format!("FD{}: {current}   Next: {next}", number + 1));
        }
        lines.push(
            "Next Disk returns to the game. Eject stays here. Esc closes without swapping."
                .to_string(),
        );
        lines.push("When the game waits for a disk, this page opens by itself.".to_string());
        lines
    }
}

impl Component for ShellOverlay {
    type Message = ShellMessage;
    type Output = Infallible;
    type Effect = ShellEffect;
    type Input<'a> = ();

    const LAYER: Layer = Layer::Modal(SHELL_LAYER_ID);

    fn messages(&mut self) -> &mut Vec<ShellMessage> {
        &mut self.messages
    }

    /// Draws the panel: the tab bar, the rows of the current page with
    /// their values between < >, and the note lines below. Up/Down move
    /// the selection, Left/Right adjust, Enter activates, the shoulder
    /// buttons and clicks switch pages.
    fn view(
        &mut self,
        context: &mut UiContext,
        area: Rect,
        _input: (),
        messages: &mut Vec<ShellMessage>,
    ) {
        let theme = context.theme;
        let response = modal_in(context, SHELL_LAYER_ID, area, PANEL_SIZE, "Ctrl+Tab Shell");
        if response.closed {
            messages.push(ShellMessage::Close);
        }
        let content = response.content;
        let (tab_rect, rest) = content.cut_top(theme.control_height);
        let tabs: Vec<Tab> = SHELL_TABS.iter().map(|name| Tab::new(name, None)).collect();
        let tab_before = self.tab;
        if tab_bar(context, TABS_ID, tab_rect, &tabs, &mut self.tab) && self.tab != tab_before {
            self.selected = 0;
            context.request_pass();
        }
        self.selected = self.selected.min(Self::row_count(self.tab) - 1);

        let rows_id = UiId::from(ROWS_ID);
        let rows_area = rest.cut_top(theme.gap * 0.5).1;
        context.default_focus(rows_id);
        context.focusable(rows_id, rows_area, ROW_KEYS);
        if let Some(navigation) = context.navigation(rows_id) {
            let count = Self::row_count(self.tab);
            match navigation {
                Navigation::Up => self.selected = (self.selected + count - 1) % count,
                Navigation::Down => self.selected = (self.selected + 1) % count,
                Navigation::PageUp | Navigation::Home => self.selected = 0,
                Navigation::PageDown | Navigation::End => self.selected = count - 1,
                Navigation::Left | Navigation::Right => {
                    // DISK rows run on Left/Right as well as Enter,
                    // so a pad swaps disks without hunting for the
                    // confirm button. Other action rows (CHEAT)
                    // stay Enter-only.
                    let direction = if navigation == Navigation::Left {
                        -1
                    } else {
                        1
                    };
                    if self.tab == TAB_DISK {
                        if let Some(effect) = Self::activate(self.tab, self.selected) {
                            messages.push(ShellMessage::Action(effect));
                        }
                    } else if self.adjust(self.tab, self.selected, direction) {
                        messages.push(ShellMessage::Changed);
                    }
                }
                Navigation::Next
                | Navigation::Previous
                | Navigation::PreviousTab
                | Navigation::NextTab => {}
            }
            context.request_pass();
        }
        if context.confirmed(rows_id) {
            match Self::activate(self.tab, self.selected) {
                Some(effect) => messages.push(ShellMessage::Action(effect)),
                None => {
                    if self.adjust(self.tab, self.selected, 1) {
                        messages.push(ShellMessage::Changed);
                    }
                }
            }
            context.request_pass();
        }

        // Rows. The value sits at the right between < >; clicking the
        // label selects the row, clicking < or > adjusts it, and
        // clicking a CHEAT row activates it.
        let row_height = theme.row_height;
        let value_width = 190.0;
        for row in 0..Self::row_count(self.tab) {
            let rect = Rect::new(
                rows_area.x,
                rows_area.y + row as f32 * row_height,
                rows_area.width,
                row_height,
            );
            let selected = row == self.selected;
            if selected {
                context.fill(rect, theme.colors.selection_focused);
            } else if context.hovered(rect) {
                context.fill(rect, theme.colors.row_hover);
            }
            let label_rect = Rect::new(
                rect.x + theme.padding,
                rect.y,
                rect.width - value_width,
                rect.height,
            );
            label(
                context,
                label_rect,
                &theme.body(),
                Self::row_label(self.tab, row),
                Align::Start,
                Truncation::End,
            );
            let value_rect =
                Rect::new(rect.right() - value_width, rect.y, value_width, rect.height);
            let value = if Self::activate(self.tab, row).is_some() {
                self.row_value(self.tab, row)
            } else {
                format!("< {} >", self.row_value(self.tab, row))
            };
            label(
                context,
                value_rect,
                &theme.body(),
                &value,
                Align::Center,
                // Disk file names keep their extension visible.
                if self.tab == TAB_DISK {
                    Truncation::Middle
                } else {
                    Truncation::End
                },
            );
            let minus = Rect::new(value_rect.x, rect.y, 44.0, rect.height);
            let plus = Rect::new(value_rect.right() - 44.0, rect.y, 44.0, rect.height);
            if context
                .button_behavior(rows_id.child("row").indexed(row), label_rect)
                .pressed
            {
                self.selected = row;
                context.set_focus(rows_id);
                if let Some(effect) = Self::activate(self.tab, row) {
                    messages.push(ShellMessage::Action(effect));
                }
                context.request_pass();
            }
            if context
                .button_behavior(rows_id.child("minus").indexed(row), minus)
                .pressed
            {
                self.selected = row;
                context.set_focus(rows_id);
                if self.tab == TAB_DISK {
                    if let Some(effect) = Self::activate(self.tab, row) {
                        messages.push(ShellMessage::Action(effect));
                    }
                } else if self.adjust(self.tab, row, -1) {
                    messages.push(ShellMessage::Changed);
                }
                context.request_pass();
            }
            if context
                .button_behavior(rows_id.child("plus").indexed(row), plus)
                .pressed
            {
                self.selected = row;
                context.set_focus(rows_id);
                match Self::activate(self.tab, row) {
                    Some(effect) => messages.push(ShellMessage::Action(effect)),
                    None => {
                        if self.adjust(self.tab, row, 1) {
                            messages.push(ShellMessage::Changed);
                        }
                    }
                }
                context.request_pass();
            }
        }

        // Note lines and the footer under the rows.
        let notes_y = rows_area.y + Self::row_count(self.tab) as f32 * row_height + theme.gap;
        for (index, line) in self.note_lines(self.tab).iter().enumerate() {
            let rect = Rect::new(
                rows_area.x + theme.padding,
                notes_y + index as f32 * (theme.small_text_size + 6.0),
                rows_area.width - theme.padding * 2.0,
                theme.small_text_size + 6.0,
            );
            label(
                context,
                rect,
                &theme.dim(),
                line,
                Align::Start,
                Truncation::End,
            );
        }
        let footer = Rect::new(
            content.x + theme.padding,
            content.bottom() - row_height,
            content.width - theme.padding * 2.0,
            row_height,
        );
        label(
            context,
            footer,
            &theme.dim(),
            "Up/Down select, Left/Right adjust, Enter confirm, Ctrl+Tab / Esc close",
            Align::Start,
            Truncation::End,
        );
    }

    fn update(
        &mut self,
        message: ShellMessage,
        update: &mut Update<'_, ShellEffect>,
    ) -> Status<Infallible> {
        match message {
            ShellMessage::Close => Status::Closed,
            ShellMessage::Changed => {
                update.emit(ShellEffect::Changed(self.settings));
                Status::Open
            }
            ShellMessage::Action(effect) => {
                update.emit(effect);
                // Quick save and the DISK actions stay in the shell
                // so the player sees the result; the session closes
                // the shell itself after a successful next-disk
                // swap. The others return to the game at once.
                match effect {
                    ShellEffect::QuickSave
                    | ShellEffect::NextDisk(_)
                    | ShellEffect::EjectDisk(_) => Status::Open,
                    _ => Status::Closed,
                }
            }
        }
    }
}

/// The persisted SOUND / CONTROL values of the shell, as written to
/// `retrox68k-shell.ini` beside the engine executable. VIDEO values are
/// not persisted here: the launcher F2 settings pass them on every
/// launch and would override a second store.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct ShellPersisted {
    /// The FM/ADPCM volume in percent, 0..=100.
    pub volume: u32,
    /// The FM/ADPCM output is muted.
    pub mute: bool,
    /// The gamepad left-stick deadzone in percent, 5..=60.
    pub deadzone: u32,
    /// The A and B pad buttons are swapped.
    pub swap_ab: bool,
    /// The keyboard fallback feeds player 1.
    pub keyboard_fallback: bool,
}

impl Default for ShellPersisted {
    fn default() -> Self {
        Self {
            volume: 100,
            mute: false,
            deadzone: 50,
            swap_ab: false,
            keyboard_fallback: true,
        }
    }
}

impl ShellPersisted {
    /// The persisted part of `settings`.
    pub(crate) fn from_settings(settings: &ShellSettings) -> Self {
        Self {
            volume: settings.volume,
            mute: settings.mute,
            deadzone: settings.deadzone,
            swap_ab: settings.swap_ab,
            keyboard_fallback: settings.keyboard_fallback,
        }
    }

    /// Parses the ini text; unknown keys and bad values keep the
    /// defaults, and every value is clamped to its row range.
    pub(crate) fn parse(text: &str) -> Self {
        let mut persisted = Self::default();
        for line in text.lines() {
            let line = line.trim();
            let Some((key, value)) = line.split_once('=') else {
                continue;
            };
            let (key, value) = (key.trim(), value.trim());
            let flag = |value: &str| match value {
                "on" | "1" | "true" => Some(true),
                "off" | "0" | "false" => Some(false),
                _ => None,
            };
            match key {
                "Volume" => {
                    if let Ok(volume) = value.parse::<u32>() {
                        persisted.volume = volume.min(100);
                    }
                }
                "Mute" => {
                    if let Some(mute) = flag(value) {
                        persisted.mute = mute;
                    }
                }
                "Deadzone" => {
                    if let Ok(deadzone) = value.parse::<u32>() {
                        persisted.deadzone = deadzone.clamp(5, 60);
                    }
                }
                "SwapAB" => {
                    if let Some(swap_ab) = flag(value) {
                        persisted.swap_ab = swap_ab;
                    }
                }
                "KeyboardFallback" => {
                    if let Some(fallback) = flag(value) {
                        persisted.keyboard_fallback = fallback;
                    }
                }
                _ => {}
            }
        }
        persisted
    }

    /// The ini text of these values.
    pub(crate) fn to_ini(&self) -> String {
        let on_off = |value: bool| if value { "on" } else { "off" };
        format!(
            "; RetroX68K shell settings (SOUND / CONTROL).\n\
             ; VIDEO defaults live in the launcher F2 settings.\n\
             Volume={}\nMute={}\nDeadzone={}\nSwapAB={}\nKeyboardFallback={}\n",
            self.volume,
            on_off(self.mute),
            self.deadzone,
            on_off(self.swap_ab),
            on_off(self.keyboard_fallback),
        )
    }
}

#[cfg(test)]
mod tests {
    use gui::ui::Navigation;

    use super::*;
    use crate::gui_test_support::GuiHarness;

    /// Runs one pass of `overlay` over the whole target of `gui` and
    /// returns the status and the effects of the pass.
    fn pass(
        gui: &mut GuiHarness,
        overlay: &mut ShellOverlay,
    ) -> (Status<Infallible>, Vec<ShellEffect>) {
        let area = Rect::new(
            0.0,
            0.0,
            gui.viewport.width as f32 / gui.viewport.scale,
            gui.viewport.height as f32 / gui.viewport.scale,
        );
        gui.run_component(overlay, area, ())
    }

    /// A DISK state with FD1 on Disk1 of three and FD2 empty.
    fn disks() -> ShellDisks {
        ShellDisks {
            drives: [
                ShellDrive {
                    current: Some("Disk1.dim".to_string()),
                    next: Some("Disk3.dim".to_string()),
                    index: Some(0),
                    total: 3,
                },
                ShellDrive {
                    current: None,
                    next: Some("Disk2.dim".to_string()),
                    index: None,
                    total: 3,
                },
            ],
        }
    }

    #[test]
    fn every_page_has_rows_with_values() {
        assert_eq!(SHELL_TABS, ["VIDEO", "SOUND", "CONTROL", "DISK", "CHEAT"]);
        let overlay = ShellOverlay::new(ShellSettings::default(), disks());
        for tab in 0..SHELL_TABS.len() {
            assert!(ShellOverlay::row_count(tab) > 0, "{}", SHELL_TABS[tab]);
            for row in 0..ShellOverlay::row_count(tab) {
                assert!(!ShellOverlay::row_label(tab, row).is_empty());
                assert!(!overlay.row_value(tab, row).is_empty());
            }
            assert!(!overlay.note_lines(tab).is_empty());
        }
    }

    #[test]
    fn disk_page_shows_current_next_and_empty_states() {
        let overlay = ShellOverlay::new(ShellSettings::default(), disks());
        assert_eq!(ShellOverlay::row_label(TAB_DISK, 0), "FD1 Next Disk");
        assert_eq!(overlay.row_value(TAB_DISK, 0), "Disk3.dim");
        assert_eq!(ShellOverlay::row_label(TAB_DISK, 1), "FD1 Eject");
        assert_eq!(overlay.row_value(TAB_DISK, 1), "Disk1.dim");
        assert_eq!(overlay.row_value(TAB_DISK, 2), "Disk2.dim");
        assert_eq!(overlay.row_value(TAB_DISK, 3), "Empty");
        let notes = overlay.note_lines(TAB_DISK).join("\n");
        assert!(
            notes.contains("FD1: Disk1.dim (1/3)   Next: Disk3.dim"),
            "{notes}"
        );
        assert!(
            notes.contains("FD2: Empty (list of 3)   Next: Disk2.dim"),
            "{notes}"
        );

        // No disks at all, and a mounted only disk: the page says
        // so instead of offering a swap that cannot happen.
        let empty = ShellOverlay::new(ShellSettings::default(), ShellDisks::default());
        assert_eq!(empty.row_value(TAB_DISK, 0), "No disks in list");
        assert_eq!(empty.row_value(TAB_DISK, 1), "Empty");
        let only = ShellOverlay::new(
            ShellSettings::default(),
            ShellDisks {
                drives: [
                    ShellDrive {
                        current: Some("Only.dim".to_string()),
                        next: None,
                        index: Some(0),
                        total: 1,
                    },
                    ShellDrive::default(),
                ],
            },
        );
        assert_eq!(only.row_value(TAB_DISK, 0), "No next disk");
        assert_eq!(only.row_value(TAB_DISK, 1), "Only.dim");
    }

    #[test]
    fn disk_rows_are_actions_and_swap_open_selects_the_drive() {
        assert_eq!(
            ShellOverlay::activate(TAB_DISK, 0),
            Some(ShellEffect::NextDisk(0))
        );
        assert_eq!(
            ShellOverlay::activate(TAB_DISK, 1),
            Some(ShellEffect::EjectDisk(0))
        );
        assert_eq!(
            ShellOverlay::activate(TAB_DISK, 2),
            Some(ShellEffect::NextDisk(1))
        );
        assert_eq!(
            ShellOverlay::activate(TAB_DISK, 3),
            Some(ShellEffect::EjectDisk(1))
        );
        let mut overlay = ShellOverlay::new_for_swap(ShellSettings::default(), disks(), 1);
        assert_eq!(overlay.tab, TAB_DISK);
        assert_eq!(overlay.selected, 2, "FD2 Next Disk row");
        assert_eq!(overlay.swap_drive(), Some(1));
        assert!(
            overlay.note_lines(TAB_DISK)[0].contains("FD2 needs the next disk"),
            "{:?}",
            overlay.note_lines(TAB_DISK)
        );
        // DISK rows never adjust a setting.
        assert!(!overlay.adjust(TAB_DISK, 0, 1));
        assert!(!overlay.adjust(TAB_DISK, 3, -1));
    }

    #[test]
    fn adjusting_clamps_and_wraps() {
        let mut overlay = ShellOverlay::new(ShellSettings::default(), disks());
        // Scaling wraps Original -> Bilinear -> Pixelart -> Original.
        overlay.settings.scaling = 2;
        assert!(overlay.adjust(0, 1, 1));
        assert_eq!(overlay.settings.scaling, 0);
        assert!(overlay.adjust(0, 1, -1));
        assert_eq!(overlay.settings.scaling, 2);
        // Percents clamp at both ends and report no change there.
        overlay.settings.volume = 100;
        assert!(!overlay.adjust(1, 0, 1));
        assert!(overlay.adjust(1, 0, -1));
        assert_eq!(overlay.settings.volume, 95);
        overlay.settings.deadzone = 5;
        assert!(!overlay.adjust(2, 0, -1));
        assert_eq!(overlay.settings.deadzone, 5);
        // Toggles flip both ways.
        assert!(overlay.adjust(0, 0, 1));
        assert!(!overlay.settings.crt);
        assert!(overlay.adjust(0, 0, -1));
        assert!(overlay.settings.crt);
        // CHEAT rows never adjust.
        assert!(!overlay.adjust(TAB_CHEAT, 0, 1));
    }

    #[test]
    fn cheat_rows_are_actions() {
        assert_eq!(
            ShellOverlay::activate(TAB_CHEAT, 0),
            Some(ShellEffect::QuickSave)
        );
        assert_eq!(
            ShellOverlay::activate(TAB_CHEAT, 1),
            Some(ShellEffect::QuickLoad)
        );
        assert_eq!(
            ShellOverlay::activate(TAB_CHEAT, 2),
            Some(ShellEffect::SendXf1)
        );
        assert_eq!(
            ShellOverlay::activate(TAB_CHEAT, 3),
            Some(ShellEffect::HardReset)
        );
        assert_eq!(ShellOverlay::activate(0, 0), None);
    }

    #[test]
    fn persisted_ini_round_trips_and_clamps() {
        let persisted = ShellPersisted {
            volume: 65,
            mute: true,
            deadzone: 30,
            swap_ab: true,
            keyboard_fallback: false,
        };
        assert_eq!(ShellPersisted::parse(&persisted.to_ini()), persisted);
        let clamped = ShellPersisted::parse("Volume=250\nDeadzone=1\nMute=maybe\nNope=3\n");
        assert_eq!(clamped.volume, 100);
        assert_eq!(clamped.deadzone, 5);
        assert!(!clamped.mute);
        assert_eq!(ShellPersisted::parse(""), ShellPersisted::default());
    }

    #[test]
    fn the_shell_draws_and_cancel_closes_it() {
        let mut gui = GuiHarness::new(1024, 768);
        let mut overlay = ShellOverlay::new(ShellSettings::default(), disks());
        assert_eq!(pass(&mut gui, &mut overlay).0, Status::Open);
        gui.input.cancel = true;
        assert_eq!(pass(&mut gui, &mut overlay).0, Status::Closed);
    }

    #[test]
    fn down_and_right_move_and_adjust() {
        let mut gui = GuiHarness::new(1024, 768);
        let mut overlay = ShellOverlay::new(ShellSettings::default(), disks());
        pass(&mut gui, &mut overlay);
        gui.input.navigation = Some(Navigation::Down);
        pass(&mut gui, &mut overlay);
        assert_eq!(overlay.selected, 1);
        gui.input.navigation = Some(Navigation::Right);
        pass(&mut gui, &mut overlay);
        assert_eq!(overlay.settings.scaling, 0);
    }

    #[test]
    fn disk_page_draws_and_right_and_enter_run_the_row() {
        let mut gui = GuiHarness::new(1024, 768);
        let mut overlay = ShellOverlay::new_for_swap(ShellSettings::default(), disks(), 0);
        assert_eq!(pass(&mut gui, &mut overlay).0, Status::Open);
        // Right on the FD1 Next Disk row runs it and stays open;
        // the session closes the shell once the swap took.
        gui.input.navigation = Some(Navigation::Right);
        let (status, effects) = pass(&mut gui, &mut overlay);
        assert_eq!(status, Status::Open);
        assert_eq!(effects, [ShellEffect::NextDisk(0)]);
        // Down to FD1 Eject, Enter runs it and stays open.
        gui.input.navigation = Some(Navigation::Down);
        pass(&mut gui, &mut overlay);
        gui.input.confirm = true;
        let (status, effects) = pass(&mut gui, &mut overlay);
        assert_eq!(status, Status::Open);
        assert_eq!(effects, [ShellEffect::EjectDisk(0)]);
    }
}
