//! PPI glue: joystick port reads and ADPCM control on port C.
//!
//! Two pad types share the PPI ports. The normal X68000 pad is a plain
//! two-button Atari-style stick. The Mega Drive 6-button pad (through
//! the Chernobyl adapter wiring) multiplexes six buttons plus START and
//! MODE onto the same pins: PPI port C bit 4 (port 1, JS8) / bit 5
//! (port 2, JT8) drives the pad SELECT line (pin 8), and each SELECT
//! transition advances a page counter. The page table (active low,
//! bit 7 and bit 4 always read 1) is:
//!
//! | page | SEL | bit6  | bit5 | bit3  | bit2 | bit1 | bit0 |
//! |------|-----|-------|------|-------|------|------|------|
//! | 0, 2 | 0   | START | A    | 0     | 0    | DOWN | UP   |
//! | 1, 3 | 1   | C     | B    | RIGHT | LEFT | DOWN | UP   |
//! | 4    | 0   | START | A    | 0     | 0    | 0    | 0    |
//! | 5    | 1   | C     | B    | MODE  | X    | Y    | Z    |
//! | 6    | 0   | START | A    | 1     | 1    | 1    | 1    |
//! | 7    | 1   | C     | B    | RIGHT | LEFT | DOWN | UP   |
//!
//! Pages 4 and 6 are the 6-button identification signatures. If SELECT
//! does not change for about a millisecond the pad counter resets, so a
//! game polling once per frame always starts at page 0/1. Host mapping:
//! trigger1=A, trigger2=B, button_c=C, button_x=X, button_y=Y,
//! button_z=Z, run=START, select=MODE. MD6 is opt-in per game
//! (`--x68k-pad md6`); the default stays the normal two-button pad so
//! ordinary games never see the multiplexed pages.

use common::{JoystickState, TraceSink};
use device::i8255::I8255Write;

pub use device::gameport_x68k::X68kPadType;

use super::X68kBus;

/// Port C bit disabling the right ADPCM output line when set.
const PORT_C_ADPCM_RIGHT_OFF: u8 = 0x01;
/// Port C bit disabling the left ADPCM output line when set.
const PORT_C_ADPCM_LEFT_OFF: u8 = 0x02;
/// Shift of the two ADPCM divider bits within port C.
const PORT_C_ADPCM_DIVIDER_SHIFT: u8 = 2;

/// Active-low joystick bit for the up direction.
const JOYSTICK_UP: u8 = 0x01;
/// Active-low joystick bit for the down direction.
const JOYSTICK_DOWN: u8 = 0x02;
/// Active-low joystick bit for the left direction.
const JOYSTICK_LEFT: u8 = 0x04;
/// Active-low joystick bit for the right direction.
const JOYSTICK_RIGHT: u8 = 0x08;
/// Active-low joystick bit for button A.
const JOYSTICK_BUTTON_A: u8 = 0x20;
/// Active-low joystick bit for button B.
const JOYSTICK_BUTTON_B: u8 = 0x40;
/// Port C bit driving joystick port 1 SELECT (JS8, MD pad pin 8).
const PORT_C_JOY1_SELECT: u8 = 0x10;
/// Port C bit driving joystick port 2 SELECT (JT8, MD pad pin 8).
const PORT_C_JOY2_SELECT: u8 = 0x20;
/// Idle time after which an MD6 pad page counter resets (about 1 ms,
/// matching the XEiJ reference behaviour).
const MD6_PAGE_TIMEOUT_MS: u64 = 1;

/// Encodes a two-button pad as the active-low PPI port byte.
///
/// Opposing directions cancel each other; the select chord pulls both up and
/// down low, and the run chord pulls both left and right low.
fn encode_joystick(state: JoystickState) -> u8 {
    let mut value = 0xFF;
    if state.up && !state.down {
        value &= !JOYSTICK_UP;
    }
    if state.down && !state.up {
        value &= !JOYSTICK_DOWN;
    }
    if state.select {
        value &= !(JOYSTICK_UP | JOYSTICK_DOWN);
    }
    if state.left && !state.right {
        value &= !JOYSTICK_LEFT;
    }
    if state.right && !state.left {
        value &= !JOYSTICK_RIGHT;
    }
    if state.run {
        value &= !(JOYSTICK_LEFT | JOYSTICK_RIGHT);
    }
    if state.trigger1 {
        value &= !JOYSTICK_BUTTON_A;
    }
    if state.trigger2 {
        value &= !JOYSTICK_BUTTON_B;
    }
    value
}

/// Encodes one MD6 pad page as the active-low PPI port byte.
fn encode_md6(state: JoystickState, page: u8) -> u8 {
    let mut value = 0xFF;
    let clear = |value: &mut u8, bit: u8, pressed: bool| {
        if pressed {
            *value &= !bit;
        }
    };
    match page % 8 {
        // SEL low: START/A plus forced signature bits on the directions.
        0 | 2 => {
            clear(&mut value, JOYSTICK_BUTTON_B, state.run);
            clear(&mut value, JOYSTICK_BUTTON_A, state.trigger1);
            value &= !(JOYSTICK_LEFT | JOYSTICK_RIGHT);
            clear(&mut value, JOYSTICK_DOWN, state.down && !state.up);
            clear(&mut value, JOYSTICK_UP, state.up && !state.down);
        }
        4 => {
            clear(&mut value, JOYSTICK_BUTTON_B, state.run);
            clear(&mut value, JOYSTICK_BUTTON_A, state.trigger1);
            value &= !(JOYSTICK_UP | JOYSTICK_DOWN | JOYSTICK_LEFT | JOYSTICK_RIGHT);
        }
        6 => {
            clear(&mut value, JOYSTICK_BUTTON_B, state.run);
            clear(&mut value, JOYSTICK_BUTTON_A, state.trigger1);
        }
        // SEL high, extra-buttons page: MODE/X/Y/Z on the directions.
        5 => {
            clear(&mut value, JOYSTICK_BUTTON_B, state.button_c);
            clear(&mut value, JOYSTICK_BUTTON_A, state.trigger2);
            clear(&mut value, JOYSTICK_RIGHT, state.select);
            clear(&mut value, JOYSTICK_LEFT, state.button_x);
            clear(&mut value, JOYSTICK_DOWN, state.button_y);
            clear(&mut value, JOYSTICK_UP, state.button_z);
        }
        // SEL high, normal page: C/B plus directions.
        _ => {
            clear(&mut value, JOYSTICK_BUTTON_B, state.button_c);
            clear(&mut value, JOYSTICK_BUTTON_A, state.trigger2);
            clear(&mut value, JOYSTICK_RIGHT, state.right && !state.left);
            clear(&mut value, JOYSTICK_LEFT, state.left && !state.right);
            clear(&mut value, JOYSTICK_DOWN, state.down && !state.up);
            clear(&mut value, JOYSTICK_UP, state.up && !state.down);
        }
    }
    value
}

impl<T: TraceSink> X68kBus<T> {
    /// Selects the pad type on both PPI joystick ports.
    pub fn set_pad_type(&mut self, pad_type: X68kPadType) {
        self.pad_type = pad_type;
        self.md6_page = [0, 0];
        self.md6_last_change = [self.current_cycle, self.current_cycle];
    }

    /// The pad type currently selected on the PPI joystick ports.
    pub fn pad_type(&self) -> X68kPadType {
        self.pad_type
    }

    /// Whether the MD6 page counter of `index` has timed out.
    fn md6_timed_out(&self, index: usize) -> bool {
        let timeout = self.cpu_clock_hz * MD6_PAGE_TIMEOUT_MS / 1000;
        self.current_cycle
            .saturating_sub(self.md6_last_change[index])
            > timeout
    }

    /// SELECT level for joystick port `index` from the port C latch.
    fn md6_select(&self, index: usize) -> bool {
        let bit = if index == 0 {
            PORT_C_JOY1_SELECT
        } else {
            PORT_C_JOY2_SELECT
        };
        self.ppi.port_c() & bit != 0
    }

    /// Advances MD6 page counters after a port C write changed SELECT.
    fn md6_port_c_changed(&mut self, old_port_c: u8) {
        if !matches!(
            self.pad_type,
            X68kPadType::MegaDrive6 | X68kPadType::Capcom6
        ) {
            return;
        }
        for index in 0..2 {
            let bit = if index == 0 {
                PORT_C_JOY1_SELECT
            } else {
                PORT_C_JOY2_SELECT
            };
            let old = old_port_c & bit != 0;
            let new = self.md6_select(index);
            if old != new {
                self.md6_page[index] = if self.md6_timed_out(index) {
                    u8::from(new)
                } else {
                    (self.md6_page[index] + 1) % 8
                };
                self.md6_last_change[index] = self.current_cycle;
            }
        }
    }

    /// Encodes joystick port `index` for a PPI read.
    fn encode_port(&mut self, index: usize) -> u8 {
        match self.pad_type {
            X68kPadType::TwoButton => encode_joystick(self.joystick_ports[index]),
            X68kPadType::MegaDrive6 | X68kPadType::Capcom6 => {
                if self.md6_timed_out(index) {
                    self.md6_page[index] = u8::from(self.md6_select(index));
                }
                encode_md6(self.joystick_ports[index], self.md6_page[index])
            }
        }
    }

    /// Updates the pad state feeding the PPI joystick port at `index`.
    pub fn set_joystick(&mut self, index: usize, state: JoystickState) {
        if let Some(port) = self.joystick_ports.get_mut(index) {
            *port = state;
        }
    }

    /// Reads a PPI register byte at an odd address.
    pub(super) fn read_ppi_register(&mut self, address: u32) -> u8 {
        let select = ((address & 7) >> 1) as u8;
        let port_a = self.encode_port(0);
        let port_b = self.encode_port(1);
        self.ppi.set_port_a(port_a);
        self.ppi.set_port_b(port_b);
        self.ppi.read(select)
    }

    /// Writes a PPI register byte at an odd address.
    pub(super) fn write_ppi_register(&mut self, address: u32, value: u8) {
        let select = ((address & 7) >> 1) as u8;
        let old_port_c = self.ppi.port_c();
        match self.ppi.write(select, value) {
            I8255Write::PortC | I8255Write::Mode => {
                self.md6_port_c_changed(old_port_c);
                self.apply_ppi_port_c();
            }
            I8255Write::PortA | I8255Write::PortB | I8255Write::None => {}
        }
    }

    /// Routes the port C latch to the ADPCM divider and output lines.
    fn apply_ppi_port_c(&mut self) {
        let value = self.ppi.port_c();
        let old_period = self.adpcm_byte_period();
        self.adpcm
            .set_divider((value >> PORT_C_ADPCM_DIVIDER_SHIFT) & 3);
        self.retime_adpcm_byte_event(old_period);
        self.adpcm.set_output_enable(
            value & PORT_C_ADPCM_LEFT_OFF == 0,
            value & PORT_C_ADPCM_RIGHT_OFF == 0,
        );
    }
}

#[cfg(test)]
mod tests {
    use common::{Bus, JoystickState, M68000AccessSize, M68000FunctionCode};

    use crate::{
        X68kBus, X68kModel,
        bus::test_support::{access, bus},
    };

    fn write_register(bus: &mut X68kBus, address: u32, value: u8) {
        bus.m68000_write(
            access(
                address,
                M68000AccessSize::Byte,
                M68000FunctionCode::SupervisorData,
            ),
            u16::from(value),
        )
        .unwrap();
    }

    fn read_register(bus: &mut X68kBus, address: u32) -> u8 {
        bus.m68000_read(access(
            address,
            M68000AccessSize::Byte,
            M68000FunctionCode::SupervisorData,
        ))
        .unwrap() as u8
    }

    #[test]
    fn port_c_writes_select_the_adpcm_divider_and_output_lines() {
        let mut bus = bus(X68kModel::X68000);
        write_register(&mut bus, 0xE9A007, 0x92);
        write_register(&mut bus, 0xE9A005, 0x0B);
        assert_eq!(read_register(&mut bus, 0xE9A005), 0x0B);
        assert_eq!(bus.adpcm.divider_ratio(), Some(512));
        assert_eq!(bus.adpcm.sampling_rate_hz(), Some(15_625));

        write_register(&mut bus, 0xE9A005, 0x00);
        assert_eq!(bus.adpcm.divider_ratio(), Some(1024));

        write_register(&mut bus, 0xE9A005, 0x04);
        assert_eq!(bus.adpcm.divider_ratio(), Some(768));

        write_register(&mut bus, 0xE9A005, 0x0C);
        assert_eq!(bus.adpcm.divider_ratio(), None);
    }

    #[test]
    fn joystick_ports_report_directions_and_buttons_active_low() {
        let mut bus = bus(X68kModel::X68000);
        write_register(&mut bus, 0xE9A007, 0x92);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xFF);
        assert_eq!(read_register(&mut bus, 0xE9A003), 0xFF);

        bus.set_joystick(
            0,
            JoystickState {
                up: true,
                trigger1: true,
                ..JoystickState::default()
            },
        );
        bus.set_joystick(
            1,
            JoystickState {
                right: true,
                trigger2: true,
                ..JoystickState::default()
            },
        );
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xDE);
        assert_eq!(read_register(&mut bus, 0xE9A003), 0xB7);

        // The window mirrors every 8 bytes.
        assert_eq!(read_register(&mut bus, 0xE9A009), 0xDE);

        bus.set_joystick(0, JoystickState::default());
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xFF);
    }

    #[test]
    fn opposing_directions_cancel_unless_chorded() {
        let mut bus = bus(X68kModel::X68000);
        write_register(&mut bus, 0xE9A007, 0x92);

        bus.set_joystick(
            0,
            JoystickState {
                up: true,
                down: true,
                left: true,
                right: true,
                ..JoystickState::default()
            },
        );
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xFF);

        // Select pulls up and down low together, run pulls left and right.
        bus.set_joystick(
            0,
            JoystickState {
                select: true,
                ..JoystickState::default()
            },
        );
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xFC);

        bus.set_joystick(
            0,
            JoystickState {
                run: true,
                ..JoystickState::default()
            },
        );
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xF3);
    }

    #[test]
    fn out_of_range_joystick_indices_are_ignored() {
        let mut bus = bus(X68kModel::X68000);
        write_register(&mut bus, 0xE9A007, 0x92);
        bus.set_joystick(
            2,
            JoystickState {
                up: true,
                ..JoystickState::default()
            },
        );
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xFF);
        assert_eq!(read_register(&mut bus, 0xE9A003), 0xFF);
    }

    #[test]
    fn control_bit_set_reset_matches_direct_port_c_writes() {
        let mut bus = bus(X68kModel::X68000);
        write_register(&mut bus, 0xE9A007, 0x92);
        write_register(&mut bus, 0xE9A005, 0x0B);
        // Clear PC1 and PC0 through bit set/reset to enable both outputs.
        write_register(&mut bus, 0xE9A007, 0x02);
        write_register(&mut bus, 0xE9A007, 0x00);
        assert_eq!(read_register(&mut bus, 0xE9A005), 0x08);
        // Set PC2 while PC3 remains set to select the inhibited state.
        write_register(&mut bus, 0xE9A007, 0x05);
        assert_eq!(bus.adpcm.divider_ratio(), None);
        // Clear PC3 to leave the 1/768 selection.
        write_register(&mut bus, 0xE9A007, 0x06);
        assert_eq!(bus.adpcm.divider_ratio(), Some(768));
    }

    #[test]
    fn md6_pages_follow_the_select_sequence_on_both_ports() {
        let mut bus = bus(X68kModel::X68000);
        bus.set_pad_type(crate::X68kPadType::MegaDrive6);
        write_register(&mut bus, 0xE9A007, 0x92);
        // Port C low bits keep ADPCM outputs on; SELECT bits are PC4/PC5.
        let sel = |bus: &mut X68kBus, value: u8| write_register(bus, 0xE9A005, value);
        bus.set_joystick(
            0,
            JoystickState {
                up: true,
                trigger1: true, // MD A
                trigger2: true, // MD B
                button_c: true, // MD C
                button_x: true, // MD X
                button_y: false,
                button_z: true, // MD Z
                run: false,     // START
                select: true,   // MODE
                ..JoystickState::default()
            },
        );
        bus.set_joystick(
            1,
            JoystickState {
                right: true,
                trigger1: true,
                ..JoystickState::default()
            },
        );
        // Page 0 (SEL=0): A pressed, left+right forced low, up pressed,
        // down released (bit 1 high).
        sel(&mut bus, 0x00);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xD2);
        // 2P page 0: A pressed, no direction.
        assert_eq!(read_register(&mut bus, 0xE9A003), 0xD3);
        // Page 1 (SEL=1): C/B plus directions (up).
        sel(&mut bus, 0x30);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0x9E);
        assert_eq!(read_register(&mut bus, 0xE9A003), 0xF7); // only right pressed
        // Pages 2/3 repeat 0/1.
        sel(&mut bus, 0x00);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xD2);
        sel(&mut bus, 0x30);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0x9E);
        // Page 4 signature: direction bits all low.
        sel(&mut bus, 0x00);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xD0);
        // Page 5: MODE/X/Z pressed, Y released.
        sel(&mut bus, 0x30);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0x92);
        // Page 6 signature: direction bits all high, only A pressed.
        sel(&mut bus, 0x00);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xDF);
        // Page 7 is the normal high page again.
        sel(&mut bus, 0x30);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0x9E);
    }

    #[test]
    fn md6_page_counter_resets_after_idle_timeout() {
        let mut bus = bus(X68kModel::X68000);
        bus.set_pad_type(crate::X68kPadType::MegaDrive6);
        write_register(&mut bus, 0xE9A007, 0x92);
        bus.set_joystick(
            0,
            JoystickState {
                button_z: true,
                ..JoystickState::default()
            },
        );
        // Drive to page 5, where Z is visible on bit 0.
        for value in [0x10_u8, 0x00, 0x10, 0x00, 0x10] {
            write_register(&mut bus, 0xE9A005, value);
        }
        assert_eq!(read_register(&mut bus, 0xE9A001) & 0x01, 0x00);
        // After >1 ms idle the next read is the plain SEL-high page:
        // Z no longer leaks onto the up direction.
        bus.current_cycle += bus.cpu_clock_hz / 100;
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xFF);
        // And a fresh SELECT sequence starts from page 0 again.
        write_register(&mut bus, 0xE9A005, 0x00);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xF3);
    }

    #[test]
    fn two_button_default_ignores_select_bits() {
        let mut bus = bus(X68kModel::X68000);
        write_register(&mut bus, 0xE9A007, 0x92);
        bus.set_joystick(
            0,
            JoystickState {
                left: true,
                button_c: true,
                button_x: true,
                ..JoystickState::default()
            },
        );
        write_register(&mut bus, 0xE9A005, 0x00);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xFB);
        write_register(&mut bus, 0xE9A005, 0x30);
        assert_eq!(read_register(&mut bus, 0xE9A001), 0xFB);
    }
}
