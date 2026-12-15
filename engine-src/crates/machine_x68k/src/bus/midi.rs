//! CZ-6BM1 MIDI board glue: the YM3802 register window, level-4 interrupt
//! vectoring, and routing of transmitted bytes into an installed Roland
//! sound module.

use common::TraceSink;
use device::ym3802::{YM3802_CLKM_HZ, Ym3802};

use super::X68kBus;
use crate::clock::cycle_to_tick;

impl<T: TraceSink> X68kBus<T> {
    /// Reads a YM3802 register byte at an odd card address.
    pub(super) fn read_midi_register(&mut self, address: u32) -> u8 {
        self.synchronize_devices();
        let tick = cycle_to_tick(self.current_cycle, YM3802_CLKM_HZ, self.cpu_clock_hz);
        let offset = ((address >> 1) & 7) as u8;
        let value = self
            .midi_card
            .as_mut()
            .expect("validated MIDI card")
            .read_register(offset, tick);
        self.schedule_events();
        value
    }

    /// Writes a YM3802 register byte at an odd card address.
    pub(super) fn write_midi_register(&mut self, address: u32, value: u8) {
        self.synchronize_devices();
        let tick = cycle_to_tick(self.current_cycle, YM3802_CLKM_HZ, self.cpu_clock_hz);
        let offset = ((address >> 1) & 7) as u8;
        self.midi_card
            .as_mut()
            .expect("validated MIDI card")
            .write_register(offset, value, tick);
        self.schedule_events();
    }

    /// Installs the CZ-6BM1 MIDI board with transmit-byte capture
    /// enabled. Idempotent: output (external/MT-32/SC-55) and input
    /// installation both call this, in either order, and the second
    /// call must not reset a chip the first one already configured.
    pub fn install_midi_card(&mut self) {
        if let Some(chip) = self.midi_card.as_mut() {
            chip.enable_midi_capture();
        } else {
            let mut chip = Ym3802::new();
            chip.enable_midi_capture();
            self.midi_card = Some(chip);
        }
        self.schedule_events();
    }

    /// Copies captured MIDI into `target` and returns the number of bytes written.
    pub fn flush_midi_into(&mut self, target: &mut [u8]) -> usize {
        if let Some(chip) = self.midi_card.as_mut() {
            chip.flush_midi_into(target)
        } else {
            0
        }
    }

    /// Installs the CZ-6BM1 card routing transmitted bytes to a host
    /// MIDI output device (RetroX68K external MIDI, e.g. SC-8850).
    pub fn install_external_midi(
        &mut self,
        device_substring: &str,
    ) -> Result<String, device::external_midi::ExternalMidiError> {
        let sink = device::external_midi::ExternalMidi::open(Some(device_substring))?;
        let name = sink.device_name().to_owned();
        self.install_midi_card();
        self.external_midi = Some(sink);
        Ok(name)
    }

    /// Installs the CZ-6BM1 card (even when MIDI output mode is off,
    /// so a guest sequencer/MMDSP can record) and routes a host MIDI
    /// input device into the YM3802 receive FIFO. The card stays
    /// installed even if the named input device cannot be opened;
    /// the error is reported so the caller can log it.
    pub fn install_external_midi_in(
        &mut self,
        device_substring: &str,
    ) -> Result<String, device::external_midi::ExternalMidiError> {
        self.install_midi_card();
        let source = device::external_midi_in::ExternalMidiIn::open(device_substring)?;
        let name = source.device_name().to_owned();
        self.external_midi_in = Some(source);
        Ok(name)
    }

    /// Moves queued host MIDI input bytes into the YM3802 receive
    /// FIFO, up to its free space; the host queue keeps the rest.
    /// While MIDI is muted (fast forward / boot warp) input is
    /// discarded instead, so stale notes do not burst afterwards.
    pub(super) fn pump_midi_in(&mut self) {
        let Some(source) = self.external_midi_in.as_mut() else {
            return;
        };
        if self.midi_muted {
            source.discard();
            return;
        }
        let Some(chip) = self.midi_card.as_mut() else {
            return;
        };
        let mut buffer = [0u8; 128];
        let free = chip.receive_free().min(buffer.len());
        if free == 0 {
            return;
        }
        let count = source.drain_into(&mut buffer[..free]);
        if count > 0 {
            chip.receive_bytes(&buffer[..count]);
        }
    }

    /// Feeds transmitted MIDI bytes into the note-on detector.
    /// Boot warp stops the moment music starts, so the detector
    /// watches every drained byte, muted or not. Running status and
    /// SysEx are handled; a note-on with velocity 0 is a note-off.
    pub(super) fn note_midi_bytes(&mut self, bytes: &[u8]) {
        for &byte in bytes {
            if self.midi_parse_in_sysex {
                if byte == 0xF7 {
                    self.midi_parse_in_sysex = false;
                }
                continue;
            }
            if byte >= 0xF8 {
                continue; // real-time bytes never disturb the parse
            }
            if byte & 0x80 != 0 {
                if byte == 0xF0 {
                    self.midi_parse_in_sysex = true;
                    self.midi_parse_status = 0;
                } else if byte >= 0xF0 {
                    self.midi_parse_status = 0;
                } else {
                    self.midi_parse_status = byte;
                }
                self.midi_parse_data_len = 0;
                continue;
            }
            let status = self.midi_parse_status;
            if status == 0 {
                continue;
            }
            let needed = match status & 0xF0 {
                0xC0 | 0xD0 => 1,
                _ => 2,
            };
            if (self.midi_parse_data_len as usize) < 2 {
                self.midi_parse_data[self.midi_parse_data_len as usize] = byte;
            }
            self.midi_parse_data_len += 1;
            if self.midi_parse_data_len >= needed {
                if status & 0xF0 == 0x90 && self.midi_parse_data[1] > 0 {
                    self.midi_note_on_pending = true;
                }
                self.midi_parse_data_len = 0; // running status continues
            }
        }
    }

    /// Takes whether a MIDI note-on was transmitted since last call.
    pub fn take_midi_note_on(&mut self) -> bool {
        std::mem::take(&mut self.midi_note_on_pending)
    }

    /// All-notes-off on the external MIDI sink, if installed.
    pub fn external_midi_panic(&self) {
        if let Some(sink) = self.external_midi.as_ref() {
            sink.panic();
        }
    }

    /// Mutes MIDI while emulation runs faster than real time: bytes
    /// are drained from the YM3802 and discarded instead of bursting
    /// into the SC-8850 / MT-32 at warp rate. Unmuting panics every
    /// sink so no note hangs from before the mute.
    pub fn set_midi_muted(&mut self, muted: bool) {
        if muted == self.midi_muted {
            return;
        }
        self.midi_muted = muted;
        if !muted {
            self.external_midi_panic();
            self.midi_panic_pending = true;
        }
    }

    /// Installs a Roland MT-32 sound module driven by the CZ-6BM1 card.
    #[cfg(feature = "mt32")]
    pub fn install_mt32(
        &mut self,
        rom_directory: &std::path::Path,
    ) -> Result<(), device::mt32::MuntError> {
        self.install_midi_card();
        self.mt32 = Some(device::mt32::Mt32::new(rom_directory)?);
        Ok(())
    }

    /// Installs a Roland SC-55 sound module driven by the CZ-6BM1 card.
    #[cfg(feature = "sc55")]
    pub fn install_sc55(
        &mut self,
        rom_directory: &std::path::Path,
    ) -> Result<(), device::sc55::Sc55Error> {
        self.install_midi_card();
        self.sc55 = Some(device::sc55::Sc55::new(rom_directory)?);
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use common::{Bus, CpuMode, M68000AccessSize, M68000FunctionCode};
    use device::ym3802::YM3802_CLKM_HZ;

    use crate::{
        X68kMachine, X68kModel,
        bus::{
            X68kBus,
            test_support::{access, bus, test_roms},
        },
        clock::tick_to_cycle,
    };

    /// Interrupt-vector register address of the primary card.
    const IVR_ADDRESS: u32 = 0xEAFA01;
    /// System-control register address of the primary card.
    const RGR_ADDRESS: u32 = 0xEAFA03;
    /// Interrupt-status register address of the primary card.
    const ISR_ADDRESS: u32 = 0xEAFA05;
    /// Interrupt-clear register address of the primary card.
    const ICR_ADDRESS: u32 = 0xEAFA07;
    /// Banked offset-4 register address of the primary card.
    const BANKED_4_ADDRESS: u32 = 0xEAFA09;
    /// Banked offset-5 register address of the primary card.
    const BANKED_5_ADDRESS: u32 = 0xEAFA0B;
    /// Banked offset-6 register address of the primary card.
    const BANKED_6_ADDRESS: u32 = 0xEAFA0D;
    /// CPU cycles per MIDI byte at the CLKM/32 rate on a 10 MHz model.
    const MIDI_BYTE_CYCLES: u64 = 3200;

    /// Writes one byte register through the supervisor bus.
    fn write_register(bus: &mut X68kBus, address: u32, value: u8) {
        bus.m68000_write(
            access(
                address,
                M68000AccessSize::Byte,
                M68000FunctionCode::SupervisorData,
            ),
            u16::from(value),
        )
        .expect("register write must not raise a CPU bus error");
    }

    /// Reads one byte register through the supervisor bus.
    fn read_register(bus: &mut X68kBus, address: u32) -> u8 {
        bus.m68000_read(access(
            address,
            M68000AccessSize::Byte,
            M68000FunctionCode::SupervisorData,
        ))
        .expect("register read must not raise a CPU bus error") as u8
    }

    /// Advances the bus through its scheduled events up to `target_cycle`.
    fn run_events_until(bus: &mut X68kBus, target_cycle: u64) {
        while let Some(event_cycle) = bus.next_event_cycle() {
            if event_cycle > target_cycle {
                break;
            }
            bus.set_current_cycle(event_cycle);
            bus.process_due_events();
            let _ = bus.drain_wait_cycles();
        }
        bus.set_current_cycle(target_cycle);
    }

    /// Programs the CLKM/32 MIDI rate and enables the transmitter.
    fn enable_transmitter_at_midi_rate(bus: &mut X68kBus) {
        write_register(bus, RGR_ADDRESS, 0x04);
        write_register(bus, BANKED_4_ADDRESS, 0x08);
        write_register(bus, RGR_ADDRESS, 0x05);
        write_register(bus, BANKED_5_ADDRESS, 0x01);
    }

    /// Drains the captured transmit bytes.
    fn captured(bus: &mut X68kBus) -> Vec<u8> {
        let mut bytes = [0; 32768];
        let length = bus.flush_midi_into(&mut bytes);
        bytes[..length].to_vec()
    }

    #[test]
    fn note_on_detector_handles_running_status_sysex_and_velocity_zero() {
        let mut bus = bus(X68kModel::X68000);
        // Program change, then a velocity-0 note-on (a note-off):
        // no music yet.
        bus.note_midi_bytes(&[0xC0, 0x30, 0x90, 0x40, 0x00]);
        assert!(!bus.take_midi_note_on());
        // SysEx payload bytes that look like note-ons are not notes.
        bus.note_midi_bytes(&[0xF0, 0x41, 0x90, 0x40, 0x7F, 0xF7]);
        assert!(!bus.take_midi_note_on());
        // A real note-on, then a running-status second note.
        bus.note_midi_bytes(&[0x92, 0x3C, 0x64]);
        assert!(bus.take_midi_note_on());
        assert!(!bus.take_midi_note_on(), "taken once");
        bus.note_midi_bytes(&[0x40, 0x64]);
        assert!(bus.take_midi_note_on(), "running status");
    }

    #[test]
    fn absent_card_bus_errors_across_the_window() {
        let mut bus = bus(X68kModel::X68000);
        let supervisor = M68000FunctionCode::SupervisorData;
        for address in [0xEAFA01, 0xEAFA0F] {
            assert!(
                bus.m68000_read(access(address, M68000AccessSize::Byte, supervisor))
                    .is_err()
            );
            assert!(
                bus.m68000_write(access(address, M68000AccessSize::Byte, supervisor), 0)
                    .is_err()
            );
        }
    }

    #[test]
    fn installed_card_responds_on_odd_bytes_and_rejects_even() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_midi_card();
        assert_eq!(read_register(&mut bus, IVR_ADDRESS), 0x10);
        let supervisor = M68000FunctionCode::SupervisorData;
        assert!(
            bus.m68000_read(access(0xEAFA00, M68000AccessSize::Byte, supervisor))
                .is_err()
        );
        let word = bus
            .m68000_read(access(0xEAFA00, M68000AccessSize::Word, supervisor))
            .unwrap();
        assert_eq!(word, 0xFF10);
    }

    #[test]
    fn user_mode_access_bus_errors() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_midi_card();
        assert!(
            bus.m68000_read(access(
                IVR_ADDRESS,
                M68000AccessSize::Byte,
                M68000FunctionCode::UserData
            ))
            .is_err()
        );
    }

    #[test]
    fn banked_status_register_reads_through_the_bus() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_midi_card();
        write_register(&mut bus, RGR_ADDRESS, 0x05);
        assert_eq!(read_register(&mut bus, BANKED_4_ADDRESS), 0xC4);
    }

    #[test]
    fn transmit_paces_bytes_at_ten_megahertz() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_midi_card();
        enable_transmitter_at_midi_rate(&mut bus);
        let start = bus.current_cycle();
        let stream = [0x90, 0x40, 0x7F, 0xFE];
        for value in stream {
            write_register(&mut bus, BANKED_6_ADDRESS, value);
        }
        let mut received = [0; 4];
        let mut received_length = 0;
        for (index, expected) in stream.into_iter().enumerate() {
            let count = index as u64 + 1;
            run_events_until(&mut bus, start + MIDI_BYTE_CYCLES * count - 1);
            received_length += bus.flush_midi_into(&mut received[received_length..]);
            assert_eq!(received_length, index, "byte {index} must not be early");
            run_events_until(&mut bus, start + MIDI_BYTE_CYCLES * count);
            received_length += bus.flush_midi_into(&mut received[received_length..]);
            assert_eq!(received_length, index + 1);
            assert_eq!(received[index], expected);
        }
    }

    #[test]
    fn xvi_high_speed_paces_bytes_at_sixteen_megahertz() {
        let mut bus = bus(X68kModel::X68000Xvi);
        let cpu_clock_hz = 16_666_667;
        bus.install_midi_card();
        enable_transmitter_at_midi_rate(&mut bus);
        let start = bus.current_cycle();
        for value in [0x90, 0x40, 0x7F] {
            write_register(&mut bus, BANKED_6_ADDRESS, value);
        }
        for count in 1..=3u64 {
            let byte_cycle = tick_to_cycle(320 * count, YM3802_CLKM_HZ, cpu_clock_hz);
            run_events_until(&mut bus, start + byte_cycle - 2);
            assert_eq!(
                captured(&mut bus).len(),
                0,
                "byte {count} must not be early"
            );
            run_events_until(&mut bus, start + byte_cycle + 1);
            assert_eq!(captured(&mut bus).len(), 1);
        }
    }

    #[test]
    fn fifo_empty_interrupt_asserts_level_four_and_vectors() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_midi_card();
        write_register(&mut bus, RGR_ADDRESS, 0x00);
        write_register(&mut bus, BANKED_4_ADDRESS, 0x40);
        write_register(&mut bus, BANKED_6_ADDRESS, 0x40);
        enable_transmitter_at_midi_rate(&mut bus);
        write_register(&mut bus, BANKED_6_ADDRESS, 0x90);
        assert_eq!(bus.m68000_interrupt_level(), 4);
        assert_eq!(bus.m68000_acknowledge_interrupt(4), 0x4C);
        write_register(&mut bus, ICR_ADDRESS, 0x40);
        assert_eq!(bus.m68000_interrupt_level(), 0);
    }

    #[test]
    fn acknowledge_reflects_current_cause_priority() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_midi_card();
        write_register(&mut bus, RGR_ADDRESS, 0x00);
        write_register(&mut bus, BANKED_4_ADDRESS, 0x40);
        write_register(&mut bus, BANKED_6_ADDRESS, 0xC0);
        enable_transmitter_at_midi_rate(&mut bus);
        write_register(&mut bus, BANKED_6_ADDRESS, 0x90);
        write_register(&mut bus, RGR_ADDRESS, 0x08);
        write_register(&mut bus, BANKED_4_ADDRESS, 4);
        write_register(&mut bus, BANKED_5_ADDRESS, 0x80);
        let start = bus.current_cycle();
        run_events_until(&mut bus, start + 200);
        assert_eq!(read_register(&mut bus, ISR_ADDRESS), 0xC0);
        assert_eq!(bus.m68000_acknowledge_interrupt(4), 0x4C);
        write_register(&mut bus, ICR_ADDRESS, 0x40);
        assert_eq!(bus.m68000_acknowledge_interrupt(4), 0x4E);
        write_register(&mut bus, ICR_ADDRESS, 0x80);
        assert_eq!(bus.m68000_interrupt_level(), 0);
    }

    #[test]
    fn general_timer_interrupts_through_the_cycle_domain() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_midi_card();
        write_register(&mut bus, RGR_ADDRESS, 0x00);
        write_register(&mut bus, BANKED_6_ADDRESS, 0x80);
        write_register(&mut bus, RGR_ADDRESS, 0x06);
        write_register(&mut bus, BANKED_6_ADDRESS, 0x02);
        write_register(&mut bus, RGR_ADDRESS, 0x08);
        write_register(&mut bus, BANKED_4_ADDRESS, 100);
        write_register(&mut bus, BANKED_5_ADDRESS, 0x80);
        let start = bus.current_cycle();
        run_events_until(&mut bus, start + 7_990);
        assert_eq!(bus.m68000_interrupt_level(), 0);
        run_events_until(&mut bus, start + 8_010);
        assert_eq!(bus.m68000_interrupt_level(), 4);
        write_register(&mut bus, ICR_ADDRESS, 0x80);
        assert_eq!(bus.m68000_interrupt_level(), 0);
        run_events_until(&mut bus, start + 16_010);
        assert_eq!(bus.m68000_interrupt_level(), 4);
    }

    #[test]
    fn reset_line_resets_the_card() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_midi_card();
        enable_transmitter_at_midi_rate(&mut bus);
        write_register(&mut bus, BANKED_6_ADDRESS, 0x90);
        bus.m68000_reset_line(true);
        assert_eq!(read_register(&mut bus, IVR_ADDRESS), 0x10);
        write_register(&mut bus, RGR_ADDRESS, 0x05);
        assert_eq!(read_register(&mut bus, BANKED_4_ADDRESS), 0xC4);
    }

    #[test]
    fn cpu_space_iack_reads_the_midi_vector() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_midi_card();
        write_register(&mut bus, RGR_ADDRESS, 0x00);
        write_register(&mut bus, BANKED_4_ADDRESS, 0x40);
        write_register(&mut bus, BANKED_6_ADDRESS, 0x40);
        enable_transmitter_at_midi_rate(&mut bus);
        write_register(&mut bus, BANKED_6_ADDRESS, 0x90);
        let vector = bus
            .m68000_read(access(
                0xFFFFF9,
                M68000AccessSize::Byte,
                M68000FunctionCode::CpuSpace,
            ))
            .unwrap();
        assert_eq!(vector, 0x4C);
    }

    #[test]
    fn midi_in_selection_installs_card_and_guest_reads_received_bytes() {
        let mut bus = bus(X68kModel::X68000);
        // No output mode installed: selecting MIDI In alone must
        // install the CZ-6BM1 so a sequencer can record.
        let name = bus
            .install_external_midi_in("USB MIDI")
            .expect("stub input opens");
        assert!(!name.is_empty());
        assert_eq!(read_register(&mut bus, IVR_ADDRESS), 0x10);
        // Enable the receive cause, then inject as the host pump does.
        write_register(&mut bus, RGR_ADDRESS, 0x00);
        write_register(&mut bus, BANKED_6_ADDRESS, 0x20);
        bus.midi_card
            .as_mut()
            .expect("card installed")
            .receive_bytes(&[0x90, 60, 100]);
        assert_eq!(bus.m68000_interrupt_level(), 4);
        assert_eq!(read_register(&mut bus, ISR_ADDRESS), 0x20);
        write_register(&mut bus, RGR_ADDRESS, 0x03);
        assert_ne!(read_register(&mut bus, BANKED_4_ADDRESS) & 0x40, 0);
        assert_eq!(read_register(&mut bus, BANKED_6_ADDRESS), 0x90);
        assert_eq!(read_register(&mut bus, BANKED_6_ADDRESS), 60);
        assert_eq!(bus.m68000_interrupt_level(), 4);
        assert_eq!(read_register(&mut bus, BANKED_6_ADDRESS), 100);
        assert_eq!(bus.m68000_interrupt_level(), 0);
        assert_eq!(read_register(&mut bus, BANKED_4_ADDRESS), 0);
    }

    #[test]
    fn midi_card_install_is_idempotent_across_output_and_input() {
        let mut bus = bus(X68kModel::X68000);
        bus.install_external_midi_in("USB MIDI")
            .expect("stub input opens");
        bus.midi_card
            .as_mut()
            .expect("card installed")
            .receive_bytes(&[0x90, 60]);
        // A later output-side install must not reset the chip.
        bus.install_midi_card();
        write_register(&mut bus, RGR_ADDRESS, 0x03);
        assert_eq!(read_register(&mut bus, BANKED_6_ADDRESS), 0x90);
        assert_eq!(read_register(&mut bus, BANKED_6_ADDRESS), 60);
    }

    /// Boot-chain variant: the synthetic IPL programs the card and streams a
    /// deterministic MIDI sequence, so pacing runs through the real CPU loop.
    #[test]
    fn synthetic_ipl_transmits_midi_through_the_cpu_loop() {
        let stream = [
            0x90, 0x40, 0x7F, 0xC0, 0x30, 0xF0, 0x41, 0x10, 0x42, 0x12, 0xF7,
        ];
        let mut loaded = test_roms(X68kModel::X68000);
        let mut writes: Vec<(u32, u8)> = vec![
            (RGR_ADDRESS, 0x04),
            (BANKED_4_ADDRESS, 0x08),
            (RGR_ADDRESS, 0x05),
            (BANKED_5_ADDRESS, 0x01),
        ];
        writes.extend(stream.iter().map(|&value| (BANKED_6_ADDRESS, value)));
        let mut offset = 0x0008;
        for (address, value) in writes {
            let words = [
                0x13FC,
                u16::from(value),
                (address >> 16) as u16,
                address as u16,
            ];
            for word in words {
                loaded.ipl[offset..offset + 2].copy_from_slice(&word.to_be_bytes());
                offset += 2;
            }
        }
        for word in [0x4E72u16, 0x2700] {
            loaded.ipl[offset..offset + 2].copy_from_slice(&word.to_be_bytes());
            offset += 2;
        }
        let mut machine: X68kMachine =
            crate::bus::test_support::machine(X68kModel::X68000, CpuMode::High, loaded);
        machine.install_midi_card();
        machine.run_for(MIDI_BYTE_CYCLES * (stream.len() as u64 + 4));
        let mut received = [0; 11];
        let length = machine.flush_midi_into(&mut received);
        assert_eq!(received[..length], stream);
    }
}
