//! External MIDI output sink (RetroX68K addition, clean-room).
//!
//! Receives the raw byte stream captured from a guest MIDI interface
//! (YM3802 on X68000, MPU-401 elsewhere), parses it into messages, and
//! forwards them to a host MIDI output device — on Windows via WinMM,
//! selected by case-insensitive name substring (e.g. "SC-8850") so USB
//! device numbering drift does not matter. If no device matches, opening
//! fails loudly instead of silently falling back to the built-in synth:
//! hearing sound must mean the external module is really playing.
//!
//! On non-Windows hosts this is a counting/dump stub (set
//! `RETROX68K_MIDI_DUMP=<path>` to record the raw bytes) so headless
//! validation can verify the stream without hardware.

use std::collections::VecDeque;
use std::sync::mpsc::{Receiver, RecvTimeoutError, Sender, channel};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

/// Delay applied to external MIDI messages so they stay aligned with the
/// FM/ADPCM audio heard through the host audio buffer (120 ms target in
/// audio_engine). Guest MIDI bytes are produced while generating audio
/// that will only be heard one buffer later; without this delay the
/// external module plays audibly ahead of the FM part.
const MIDI_DELAY: Duration = Duration::from_millis(80);

/// Error opening the external MIDI sink.
#[derive(Debug)]
pub struct ExternalMidiError(pub String);

impl std::fmt::Display for ExternalMidiError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for ExternalMidiError {}

enum Command {
    Message(Vec<u8>, Instant),
    Panic,
    Shutdown,
}

/// A running external MIDI sink. Feed guest bytes with [`Self::feed`];
/// dropping it panics (all notes off) and closes the device.
pub struct ExternalMidi {
    sender: Sender<Command>,
    worker: Option<JoinHandle<()>>,
    // Parser state (running status / SysEx assembly).
    running_status: u8,
    pending: Vec<u8>,
    pending_needed: usize,
    in_sysex: bool,
    device_name: String,
}

impl ExternalMidi {
    /// Opens the host MIDI output whose name contains `substring`
    /// (case-insensitive). `None`/empty uses the system default and is
    /// reported as such. Fails if a non-empty substring matches nothing.
    pub fn open(substring: Option<&str>) -> Result<Self, ExternalMidiError> {
        let (sender, receiver) = channel::<Command>();
        let (ready_tx, ready_rx) = channel::<Result<String, String>>();
        let wanted = substring.unwrap_or("").to_owned();
        let worker = std::thread::Builder::new()
            .name("external-midi".into())
            .spawn(move || worker_main(receiver, wanted, ready_tx))
            .map_err(|e| ExternalMidiError(format!("cannot spawn MIDI thread: {e}")))?;
        match ready_rx.recv() {
            Ok(Ok(device_name)) => Ok(Self {
                sender,
                worker: Some(worker),
                running_status: 0,
                pending: Vec::new(),
                pending_needed: 0,
                in_sysex: false,
                device_name,
            }),
            Ok(Err(message)) => {
                let _ = worker.join();
                Err(ExternalMidiError(message))
            }
            Err(_) => Err(ExternalMidiError("MIDI thread died during open".into())),
        }
    }

    /// Name of the opened host device (or stub description).
    pub fn device_name(&self) -> &str {
        &self.device_name
    }

    /// Lists host MIDI output device names (empty on stub platforms).
    pub fn list_devices() -> Vec<String> {
        platform::list_devices()
    }

    /// Feeds raw guest MIDI bytes; complete messages are queued to the
    /// worker thread. Never blocks the emulation thread.
    pub fn feed(&mut self, bytes: &[u8]) {
        for &byte in bytes {
            self.feed_byte(byte);
        }
    }

    fn feed_byte(&mut self, byte: u8) {
        if byte >= 0xF8 {
            // Realtime: forward immediately, do not disturb parser state.
            let _ = self
                .sender
                .send(Command::Message(vec![byte], Instant::now() + MIDI_DELAY));
            return;
        }
        if self.in_sysex {
            self.pending.push(byte);
            if byte == 0xF7 || self.pending.len() >= 4096 {
                let message = std::mem::take(&mut self.pending);
                self.in_sysex = false;
                let _ = self
                    .sender
                    .send(Command::Message(message, Instant::now() + MIDI_DELAY));
            }
            return;
        }
        if byte & 0x80 != 0 {
            match byte {
                0xF0 => {
                    self.in_sysex = true;
                    self.pending = vec![byte];
                }
                0xF1 | 0xF3 => self.begin(byte, 1),
                0xF2 => self.begin(byte, 2),
                0xF6 => {
                    let _ = self
                        .sender
                        .send(Command::Message(vec![byte], Instant::now() + MIDI_DELAY));
                }
                0xF7 => {}
                _ => {
                    self.running_status = byte;
                    let needed = match byte & 0xF0 {
                        0xC0 | 0xD0 => 1,
                        _ => 2,
                    };
                    self.begin(byte, needed);
                }
            }
            return;
        }
        // Data byte.
        if self.pending_needed == 0 {
            if self.running_status == 0 {
                return; // stray data byte, drop
            }
            let needed = match self.running_status & 0xF0 {
                0xC0 | 0xD0 => 1,
                _ => 2,
            };
            self.begin(self.running_status, needed);
        }
        self.pending.push(byte);
        self.pending_needed -= 1;
        if self.pending_needed == 0 {
            let message = std::mem::take(&mut self.pending);
            let _ = self
                .sender
                .send(Command::Message(message, Instant::now() + MIDI_DELAY));
        }
    }

    fn begin(&mut self, status: u8, data_needed: usize) {
        self.pending = vec![status];
        self.pending_needed = data_needed;
    }

    /// All-notes-off on every channel; queued notes are discarded.
    pub fn panic(&self) {
        let _ = self.sender.send(Command::Panic);
    }
}

impl Drop for ExternalMidi {
    fn drop(&mut self) {
        let _ = self.sender.send(Command::Panic);
        let _ = self.sender.send(Command::Shutdown);
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

fn worker_main(receiver: Receiver<Command>, wanted: String, ready: Sender<Result<String, String>>) {
    let mut output = match platform::Output::open(&wanted) {
        Ok(output) => {
            let _ = ready.send(Ok(output.name.clone()));
            output
        }
        Err(message) => {
            let _ = ready.send(Err(message));
            return;
        }
    };
    // Messages wait in `pending` until their due time (MIDI_DELAY after
    // the guest produced them); panic discards them so no delayed note
    // sounds after an all-notes-off.
    let mut pending: VecDeque<(Instant, Vec<u8>)> = VecDeque::new();
    'worker: loop {
        let now = Instant::now();
        while let Some((due, _)) = pending.front() {
            if *due > now {
                break;
            }
            let (_, message) = pending.pop_front().expect("front checked");
            output.send(&message);
        }
        let command = match pending.front() {
            Some((due, _)) => match receiver.recv_timeout(due.saturating_duration_since(now)) {
                Ok(command) => Some(command),
                Err(RecvTimeoutError::Timeout) => None,
                Err(RecvTimeoutError::Disconnected) => break 'worker,
            },
            None => match receiver.recv() {
                Ok(command) => Some(command),
                Err(_) => break 'worker,
            },
        };
        match command {
            Some(Command::Message(message, due)) => pending.push_back((due, message)),
            Some(Command::Panic) => {
                pending.clear();
                // Discard queued messages, then silence every channel.
                // A queued Shutdown must survive the drain.
                let mut shutdown = false;
                while let Ok(queued) = receiver.try_recv() {
                    if matches!(queued, Command::Shutdown) {
                        shutdown = true;
                    }
                }
                output.panic();
                if shutdown {
                    break 'worker;
                }
            }
            Some(Command::Shutdown) => break 'worker,
            None => {}
        }
    }
    output.panic();
}

#[cfg(windows)]
#[allow(unsafe_code)] // WinMM FFI; isolated to this module
mod platform {
    use std::ffi::c_void;

    #[link(name = "winmm")]
    unsafe extern "system" {
        fn midiOutGetNumDevs() -> u32;
        fn midiOutGetDevCapsW(device_id: usize, caps: *mut MidiOutCapsW, size: u32) -> u32;
        fn midiOutOpen(
            handle: *mut *mut c_void,
            device_id: u32,
            callback: usize,
            instance: usize,
            flags: u32,
        ) -> u32;
        fn midiOutShortMsg(handle: *mut c_void, message: u32) -> u32;
        fn midiOutPrepareHeader(handle: *mut c_void, header: *mut MidiHdr, size: u32) -> u32;
        fn midiOutLongMsg(handle: *mut c_void, header: *mut MidiHdr, size: u32) -> u32;
        fn midiOutUnprepareHeader(handle: *mut c_void, header: *mut MidiHdr, size: u32) -> u32;
        fn midiOutReset(handle: *mut c_void) -> u32;
        fn midiOutClose(handle: *mut c_void) -> u32;
    }

    #[repr(C)]
    struct MidiOutCapsW {
        manufacturer_id: u16,
        product_id: u16,
        driver_version: u32,
        name: [u16; 32],
        technology: u16,
        voices: u16,
        notes: u16,
        channel_mask: u16,
        support: u32,
    }

    #[repr(C)]
    struct MidiHdr {
        data: *mut u8,
        buffer_length: u32,
        bytes_recorded: u32,
        user: usize,
        flags: u32,
        next: *mut MidiHdr,
        reserved: usize,
        offset: u32,
        reserved2: [usize; 8],
    }

    pub fn list_devices() -> Vec<String> {
        let count = unsafe { midiOutGetNumDevs() };
        (0..count)
            .map(|id| device_name(id as usize).unwrap_or_else(|| format!("<device {id}>")))
            .collect()
    }

    fn device_name(id: usize) -> Option<String> {
        let mut caps = MidiOutCapsW {
            manufacturer_id: 0,
            product_id: 0,
            driver_version: 0,
            name: [0; 32],
            technology: 0,
            voices: 0,
            notes: 0,
            channel_mask: 0,
            support: 0,
        };
        let result = unsafe {
            midiOutGetDevCapsW(id, &mut caps, std::mem::size_of::<MidiOutCapsW>() as u32)
        };
        if result != 0 {
            return None;
        }
        let end = caps.name.iter().position(|&c| c == 0).unwrap_or(32);
        Some(String::from_utf16_lossy(&caps.name[..end]))
    }

    pub struct Output {
        handle: *mut c_void,
        pub name: String,
    }

    // The handle is only touched by the worker thread that owns Output.
    unsafe impl Send for Output {}

    impl Output {
        pub fn open(wanted: &str) -> Result<Self, String> {
            let names = list_devices();
            let (device_id, name) = if wanted.is_empty() {
                (u32::MAX, "system default (MIDI Mapper)".to_string())
            } else {
                let needle = wanted.to_ascii_lowercase();
                match names
                    .iter()
                    .position(|n| n.to_ascii_lowercase().contains(&needle))
                {
                    Some(index) => (index as u32, names[index].clone()),
                    None => {
                        return Err(format!(
                            "no MIDI output device matches '{wanted}'; available: {}",
                            if names.is_empty() {
                                "(none)".to_string()
                            } else {
                                names.join(", ")
                            }
                        ));
                    }
                }
            };
            let mut handle: *mut c_void = std::ptr::null_mut();
            let result = unsafe { midiOutOpen(&mut handle, device_id, 0, 0, 0) };
            if result != 0 || handle.is_null() {
                return Err(format!(
                    "midiOutOpen failed for '{name}' (MMRESULT {result})"
                ));
            }
            Ok(Self { handle, name })
        }

        pub fn send(&mut self, message: &[u8]) {
            if message.is_empty() {
                return;
            }
            if message[0] == 0xF0 {
                self.send_long(message);
                return;
            }
            let mut packed = u32::from(message[0]);
            if message.len() > 1 {
                packed |= u32::from(message[1]) << 8;
            }
            if message.len() > 2 {
                packed |= u32::from(message[2]) << 16;
            }
            unsafe { midiOutShortMsg(self.handle, packed) };
        }

        fn send_long(&mut self, message: &[u8]) {
            let mut buffer = message.to_vec();
            let mut header = MidiHdr {
                data: buffer.as_mut_ptr(),
                buffer_length: buffer.len() as u32,
                bytes_recorded: 0,
                user: 0,
                flags: 0,
                next: std::ptr::null_mut(),
                reserved: 0,
                offset: 0,
                reserved2: [0; 8],
            };
            let size = std::mem::size_of::<MidiHdr>() as u32;
            unsafe {
                if midiOutPrepareHeader(self.handle, &mut header, size) == 0 {
                    midiOutLongMsg(self.handle, &mut header, size);
                    midiOutUnprepareHeader(self.handle, &mut header, size);
                }
            }
        }

        pub fn panic(&mut self) {
            for channel in 0..16u8 {
                for controller in [64u8, 120, 123, 121] {
                    self.send(&[0xB0 | channel, controller, 0]);
                }
            }
            unsafe { midiOutReset(self.handle) };
        }
    }

    impl Drop for Output {
        fn drop(&mut self) {
            unsafe { midiOutClose(self.handle) };
        }
    }
}

#[cfg(not(windows))]
mod platform {
    use std::io::Write;

    pub fn list_devices() -> Vec<String> {
        Vec::new()
    }

    pub struct Output {
        pub name: String,
        dump: Option<std::fs::File>,
        bytes: u64,
    }

    impl Output {
        pub fn open(wanted: &str) -> Result<Self, String> {
            let dump = std::env::var_os("RETROX68K_MIDI_DUMP")
                .and_then(|path| std::fs::File::create(path).ok());
            Ok(Self {
                name: format!("stub (no external MIDI on this platform; wanted '{wanted}')"),
                dump,
                bytes: 0,
            })
        }

        pub fn send(&mut self, message: &[u8]) {
            self.bytes += message.len() as u64;
            if let Some(dump) = self.dump.as_mut() {
                let _ = dump.write_all(message);
                let _ = dump.flush();
            }
        }

        pub fn panic(&mut self) {}
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parser_running_status_and_sysex() {
        // Feed through a stub sink and verify it opens/feeds without panic;
        // byte-exact dump verification is done via RETROX68K_MIDI_DUMP.
        let mut sink = ExternalMidi::open(Some("SC-8850")).expect("stub opens");
        sink.feed(&[0x90, 60, 100, 62, 100, 0x80, 60, 0]);
        sink.feed(&[0xF0, 0x41, 0x10, 0xF7, 0xC0, 5]);
        sink.panic();
    }
}
