//! The floppy-attention detector: decides when the guest is very
//! likely waiting for another disk, so the host can pop the disk-swap
//! window up by itself (Chang 2026-12-15: no Ctrl key for window
//! operations, the swap window appears on its own).
//!
//! Three signals, per drive:
//! - Guest software ejecting an inserted disk: immediate, definitive.
//! - Data commands against an empty slot answering NOT READY: three
//!   within two guest seconds. One or two can be a probe; a guest
//!   retrying in a loop is waiting for a disk. "Empty" is the FDD
//!   inserted line, never the forced-ready line: with forced ready an
//!   empty slot answers missing-address-mark instead, and the caller
//!   routes that here as not-ready too.
//! - Missing-address-mark for the same C/H/R: five within three guest
//!   seconds. The same sector retried is the wrong disk; scattered
//!   addresses are a scan and must not accumulate.
//!
//! After an event the drive cools down for twelve guest seconds so a
//! player who is still deciding is not nagged, and a successful
//! read/write or a media change re-arms the drive at once. All times
//! are guest CPU cycles, so boot warp (which runs guest time fast)
//! is suppressed by the host and reset when the warp ends.

use common::{FloppyAttention, FloppyAttentionReason};

/// NOT READY answers against an empty slot that mean "waiting".
const NOT_READY_THRESHOLD: usize = 3;
/// The guest-time window those answers must fall in, in seconds.
const NOT_READY_WINDOW_SECONDS: u64 = 2;
/// Missing-address-mark answers for one C/H/R that mean "wrong disk".
const MISSING_THRESHOLD: usize = 5;
/// The guest-time window those answers must fall in, in seconds.
const MISSING_WINDOW_SECONDS: u64 = 3;
/// Quiet time after an event before the same drive may ask again.
const COOLDOWN_SECONDS: u64 = 12;
/// Drives the detector watches (the two internal X68000 drives).
const DRIVES: usize = 2;

/// The per-drive detector state.
#[derive(Clone, Default)]
struct DriveState {
    /// Guest cycles of recent empty-slot NOT READY answers.
    not_ready: Vec<u64>,
    /// The C/H/R of the current missing-address-mark streak.
    missing_chr: Option<(u8, u8, u8)>,
    /// Guest cycles of the streak's answers.
    missing: Vec<u64>,
    /// The drive may not ask again before this guest cycle.
    cooldown_until: u64,
}

impl DriveState {
    /// Clears the streaks and the cooldown (success / media change /
    /// warp end): the drive is armed again.
    fn rearm(&mut self) {
        self.not_ready.clear();
        self.missing_chr = None;
        self.missing.clear();
        self.cooldown_until = 0;
    }
}

/// Pure detector: feed it FDC outcomes with guest cycles, take the
/// pending event out. No bus, no clock of its own.
pub(super) struct FloppyAttentionDetector {
    /// Guest CPU cycles per second, for the windows above.
    cycles_per_second: u64,
    drives: [DriveState; DRIVES],
    pending: Option<FloppyAttention>,
}

impl FloppyAttentionDetector {
    pub(super) fn new(cycles_per_second: u64) -> Self {
        Self {
            cycles_per_second: cycles_per_second.max(1),
            drives: [DriveState::default(), DriveState::default()],
            pending: None,
        }
    }

    /// Guest software ejected `drive`. Only an ejection of a disk
    /// that was actually inserted is an event: ejecting an empty
    /// slot (a driver probing, a repeated eject) asks for nothing.
    /// A real ejection bypasses the cooldown; the slot is empty now,
    /// so it cannot repeat until a disk goes in (which re-arms).
    pub(super) fn guest_eject(&mut self, drive: usize, was_inserted: bool) {
        if drive >= DRIVES || !was_inserted {
            return;
        }
        self.drives[drive].rearm();
        self.pending = Some(FloppyAttention {
            drive,
            reason: FloppyAttentionReason::GuestEject,
        });
    }

    /// A data command on `drive` answered NOT READY (or, under
    /// forced ready, found no sector) at guest cycle `cycle`.
    /// `inserted` is the FDD inserted line: a mounted disk that is
    /// merely not ready (motor off) is not a swap request.
    pub(super) fn not_ready(&mut self, drive: usize, cycle: u64, inserted: bool) {
        if drive >= DRIVES || inserted {
            return;
        }
        let window = NOT_READY_WINDOW_SECONDS * self.cycles_per_second;
        let state = &mut self.drives[drive];
        if cycle < state.cooldown_until {
            return;
        }
        state
            .not_ready
            .retain(|&at| cycle.saturating_sub(at) <= window);
        state.not_ready.push(cycle);
        if state.not_ready.len() >= NOT_READY_THRESHOLD {
            self.fire(drive, cycle, FloppyAttentionReason::NotReady);
        }
    }

    /// A data command on `drive` answered missing-address-mark for
    /// sector `chr` at guest cycle `cycle`, with a disk inserted.
    pub(super) fn missing_address_mark(&mut self, drive: usize, cycle: u64, chr: (u8, u8, u8)) {
        if drive >= DRIVES {
            return;
        }
        let window = MISSING_WINDOW_SECONDS * self.cycles_per_second;
        let state = &mut self.drives[drive];
        if cycle < state.cooldown_until {
            return;
        }
        if state.missing_chr != Some(chr) {
            // A different address starts a new streak: scanning a
            // disk must not accumulate into a swap request.
            state.missing_chr = Some(chr);
            state.missing.clear();
        }
        state
            .missing
            .retain(|&at| cycle.saturating_sub(at) <= window);
        state.missing.push(cycle);
        if state.missing.len() >= MISSING_THRESHOLD {
            self.fire(drive, cycle, FloppyAttentionReason::MissingAddressMark);
        }
    }

    /// A sector read/write on `drive` succeeded: whatever the guest
    /// wanted, it found it, so the drive re-arms.
    pub(super) fn success(&mut self, drive: usize) {
        if drive < DRIVES {
            self.drives[drive].rearm();
        }
    }

    /// The host inserted or ejected a disk in `drive` (a swap): the
    /// drive re-arms. A pending guest-eject event is kept; the host
    /// still has to sync its swap-list index.
    pub(super) fn media_changed(&mut self, drive: usize) {
        if drive < DRIVES {
            self.drives[drive].rearm();
        }
    }

    /// Full reset at boot-warp end: streaks, cooldowns and any event
    /// the warp suppressed are dropped, and a guest still waiting
    /// re-triggers at normal speed.
    pub(super) fn reset(&mut self) {
        for state in &mut self.drives {
            state.rearm();
        }
        self.pending = None;
    }

    /// Takes the pending event, if any.
    pub(super) fn take(&mut self) -> Option<FloppyAttention> {
        self.pending.take()
    }

    fn fire(&mut self, drive: usize, cycle: u64, reason: FloppyAttentionReason) {
        let state = &mut self.drives[drive];
        state.not_ready.clear();
        state.missing_chr = None;
        state.missing.clear();
        state.cooldown_until = cycle + COOLDOWN_SECONDS * self.cycles_per_second;
        self.pending = Some(FloppyAttention { drive, reason });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// One guest second of cycles in the tests.
    const HZ: u64 = 10_000_000;

    fn detector() -> FloppyAttentionDetector {
        FloppyAttentionDetector::new(HZ)
    }

    #[test]
    fn guest_eject_of_an_inserted_disk_is_immediate() {
        let mut detector = detector();
        detector.guest_eject(0, false);
        assert_eq!(detector.take(), None, "ejecting an empty slot asks nothing");
        detector.guest_eject(1, true);
        assert_eq!(
            detector.take(),
            Some(FloppyAttention {
                drive: 1,
                reason: FloppyAttentionReason::GuestEject,
            })
        );
        assert_eq!(detector.take(), None, "the event is taken once");
    }

    #[test]
    fn three_empty_slot_not_ready_answers_in_two_seconds_fire() {
        let mut detector = detector();
        detector.not_ready(0, 0, false);
        detector.not_ready(0, HZ / 2, false);
        assert_eq!(detector.take(), None, "two answers are still a probe");
        detector.not_ready(0, HZ, false);
        assert_eq!(
            detector.take(),
            Some(FloppyAttention {
                drive: 0,
                reason: FloppyAttentionReason::NotReady,
            })
        );
    }

    #[test]
    fn not_ready_answers_outside_the_window_do_not_accumulate() {
        let mut detector = detector();
        // One answer every 1.5 s: never three inside two seconds.
        for step in 0..6 {
            detector.not_ready(0, step * HZ * 3 / 2, false);
        }
        assert_eq!(detector.take(), None);
    }

    #[test]
    fn an_inserted_disk_is_never_a_not_ready_swap_request() {
        let mut detector = detector();
        for step in 0..5 {
            detector.not_ready(0, step * HZ / 10, true);
        }
        assert_eq!(detector.take(), None, "motor-off is not a swap request");
    }

    #[test]
    fn five_missing_marks_for_one_sector_fire_but_scans_do_not() {
        let mut detector = detector();
        // Scattered addresses: a scan, no streak.
        for record in 1..=8 {
            detector.missing_address_mark(1, u64::from(record) * HZ / 10, (0, 0, record));
        }
        assert_eq!(detector.take(), None);
        // The same C/H/R retried: the wrong disk.
        for step in 0..4 {
            detector.missing_address_mark(1, HZ + step * HZ / 10, (5, 1, 3));
        }
        assert_eq!(detector.take(), None, "four retries are not enough");
        detector.missing_address_mark(1, HZ + 4 * HZ / 10, (5, 1, 3));
        assert_eq!(
            detector.take(),
            Some(FloppyAttention {
                drive: 1,
                reason: FloppyAttentionReason::MissingAddressMark,
            })
        );
    }

    #[test]
    fn cooldown_quietens_the_drive_and_success_rearms_it() {
        let mut detector = detector();
        for step in 0..3 {
            detector.not_ready(0, step * HZ / 10, false);
        }
        assert!(detector.take().is_some());
        // Retries inside the 12 s cooldown ask nothing more.
        for step in 0..5 {
            detector.not_ready(0, HZ + step * HZ / 10, false);
        }
        assert_eq!(detector.take(), None, "cooldown");
        // A successful access re-arms at once, cooldown or not.
        detector.success(0);
        for step in 0..3 {
            detector.not_ready(0, 2 * HZ + step * HZ / 10, false);
        }
        assert!(detector.take().is_some(), "success re-armed the drive");
    }

    #[test]
    fn media_change_and_reset_rearm_and_drives_are_independent() {
        let mut detector = detector();
        for step in 0..3 {
            detector.not_ready(0, step * HZ / 10, false);
        }
        assert!(detector.take().is_some());
        // Drive 1 was never in cooldown.
        for step in 0..3 {
            detector.not_ready(1, step * HZ / 10, false);
        }
        assert_eq!(detector.take().map(|event| event.drive), Some(1));
        // A swap in drive 0 ends its cooldown.
        detector.media_changed(0);
        for step in 0..3 {
            detector.not_ready(0, HZ + step * HZ / 10, false);
        }
        assert!(detector.take().is_some());
        // Reset (warp end) drops streaks, cooldowns and pending.
        detector.not_ready(0, 2 * HZ, false);
        detector.reset();
        detector.not_ready(0, 2 * HZ, false);
        detector.not_ready(0, 2 * HZ + HZ / 10, false);
        assert_eq!(detector.take(), None, "the pre-reset answer is gone");
    }
}
