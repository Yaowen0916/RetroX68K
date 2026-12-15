//! External MIDI input source (RetroX68K addition, clean-room).
//!
//! Opens a host MIDI input device — on Windows via WinMM `midiIn`,
//! selected by case-insensitive name substring, mirroring the output
//! sink in [`crate::external_midi`] — and queues the received bytes for
//! the emulation thread to pump into a guest MIDI interface (the
//! YM3802 receive FIFO on X68000). Short messages arrive through the
//! WinMM callback; SysEx arrives through prepared long-data buffers
//! that a worker thread copies out and requeues, so the callback itself
//! only enqueues a small event and never touches guest state.
//!
//! The caller decides whether to open anything at all: the launcher's
//! default MIDI In selection is None, in which case this module is
//! never invoked and no host device is opened. If a named device does
//! not match, opening fails loudly with the available device list
//! instead of silently listening to the wrong keyboard.
//!
//! On non-Windows hosts this is a stub: set
//! `RETROX68K_MIDI_IN_FILE=<path>` to replay a raw byte file once, so
//! headless validation can verify the guest receive path without
//! hardware. Without the variable the stub simply never delivers.

use std::collections::VecDeque;
use std::sync::mpsc::{Receiver, channel};

use crate::external_midi::ExternalMidiError;

/// Host-side queue cap in bytes. Far larger than the guest receive
/// FIFO so a SysEx dump or a fast arpeggio is not lost merely because
/// the guest has not drained the chip yet; beyond this, newest bytes
/// are dropped and counted.
const HOST_QUEUE_CAPACITY: usize = 65536;

/// A running external MIDI input. Pump bytes out with
/// [`Self::drain_into`]; dropping it stops and closes the device.
pub struct ExternalMidiIn {
    receiver: Receiver<Vec<u8>>,
    pending: VecDeque<u8>,
    device_name: String,
    dropped: u64,
    // Keeps the platform input (worker thread / stub state) alive.
    _platform: platform::Input,
}

impl ExternalMidiIn {
    /// Opens the host MIDI input whose name contains `substring`
    /// (case-insensitive). Fails if nothing matches. Callers must not
    /// call this for a None/empty selection.
    pub fn open(substring: &str) -> Result<Self, ExternalMidiError> {
        let (sender, receiver) = channel::<Vec<u8>>();
        let input = platform::Input::open(substring, sender).map_err(ExternalMidiError)?;
        Ok(Self {
            receiver,
            pending: VecDeque::new(),
            device_name: input.name.clone(),
            dropped: 0,
            _platform: input,
        })
    }

    /// Name of the opened host device (or stub description).
    pub fn device_name(&self) -> &str {
        &self.device_name
    }

    /// Lists host MIDI input device names (empty on stub platforms).
    pub fn list_devices() -> Vec<String> {
        platform::list_devices()
    }

    /// Bytes dropped because the host queue was full.
    pub fn dropped_bytes(&self) -> u64 {
        self.dropped
    }

    /// Moves up to `target.len()` queued bytes into `target`,
    /// returning how many were written. Never blocks.
    pub fn drain_into(&mut self, target: &mut [u8]) -> usize {
        while let Ok(chunk) = self.receiver.try_recv() {
            for byte in chunk {
                if self.pending.len() < HOST_QUEUE_CAPACITY {
                    self.pending.push_back(byte);
                } else {
                    self.dropped += 1;
                }
            }
        }
        let count = target.len().min(self.pending.len());
        for slot in &mut target[..count] {
            *slot = self.pending.pop_front().expect("count checked");
        }
        count
    }

    /// Discards everything queued so far (used while emulation runs
    /// faster than real time, so stale notes do not burst afterwards).
    pub fn discard(&mut self) {
        self.pending.clear();
        while self.receiver.try_recv().is_ok() {}
    }
}

/// Byte length of a packed WinMM short message from its status byte.
/// WinMM always delivers complete messages (no running status).
#[cfg(any(windows, test))]
fn short_message_length(status: u8) -> usize {
    match status {
        0x80..=0xBF | 0xE0..=0xEF => 3,
        0xC0..=0xDF => 2,
        0xF1 | 0xF3 => 2,
        0xF2 => 3,
        _ => 1, // 0xF6 tune request, 0xF8..=0xFF real-time
    }
}

#[cfg(windows)]
#[allow(unsafe_code)] // WinMM FFI; isolated to this module
mod platform {
    use std::ffi::c_void;
    use std::sync::Arc;
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::mpsc::{Sender, SyncSender, sync_channel};
    use std::thread::JoinHandle;
    use std::time::Duration;

    use super::short_message_length;

    /// Callback events. The WinMM callback only ever sends one of
    /// these; all copying and buffer requeueing happens on the worker.
    enum Event {
        Short(u32),
        Long(usize),
        LongError(usize),
    }

    const CALLBACK_FUNCTION: u32 = 0x0003_0000;
    const MIM_DATA: u32 = 0x3C3;
    const MIM_LONGDATA: u32 = 0x3C4;
    const MIM_LONGERROR: u32 = 0x3C6;
    const MIM_MOREDATA: u32 = 0x3CC;
    /// SysEx buffers kept in flight; each holds one long message chunk.
    const LONG_BUFFER_COUNT: usize = 4;
    const LONG_BUFFER_SIZE: usize = 4096;

    #[link(name = "winmm")]
    unsafe extern "system" {
        fn midiInGetNumDevs() -> u32;
        fn midiInGetDevCapsW(device_id: usize, caps: *mut MidiInCapsW, size: u32) -> u32;
        fn midiInOpen(
            handle: *mut *mut c_void,
            device_id: u32,
            callback: usize,
            instance: usize,
            flags: u32,
        ) -> u32;
        fn midiInPrepareHeader(handle: *mut c_void, header: *mut MidiHdr, size: u32) -> u32;
        fn midiInAddBuffer(handle: *mut c_void, header: *mut MidiHdr, size: u32) -> u32;
        fn midiInUnprepareHeader(handle: *mut c_void, header: *mut MidiHdr, size: u32) -> u32;
        fn midiInStart(handle: *mut c_void) -> u32;
        fn midiInStop(handle: *mut c_void) -> u32;
        fn midiInReset(handle: *mut c_void) -> u32;
        fn midiInClose(handle: *mut c_void) -> u32;
    }

    #[repr(C)]
    struct MidiInCapsW {
        manufacturer_id: u16,
        product_id: u16,
        driver_version: u32,
        name: [u16; 32],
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

    /// WinMM callback: enqueue only. `instance` points at the boxed
    /// event sender, which the worker keeps alive until after
    /// `midiInClose`, so this pointer is valid for every call.
    unsafe extern "system" fn midi_in_callback(
        _handle: *mut c_void,
        message: u32,
        instance: usize,
        param1: usize,
        _param2: usize,
    ) {
        let sender = unsafe { &*(instance as *const SyncSender<Event>) };
        let event = match message {
            MIM_DATA | MIM_MOREDATA => Some(Event::Short(param1 as u32)),
            // param1 is the completed header; its user field carries
            // the buffer index (param2 is only a timestamp).
            MIM_LONGDATA => Some(Event::Long(unsafe { (*(param1 as *const MidiHdr)).user })),
            MIM_LONGERROR => Some(Event::LongError(unsafe {
                (*(param1 as *const MidiHdr)).user
            })),
            _ => None, // MIM_OPEN / MIM_CLOSE / MIM_ERROR: nothing to queue
        };
        if let Some(event) = event {
            // Bounded channel: a flooded callback drops instead of
            // blocking the driver thread.
            let _ = sender.try_send(event);
        }
    }

    pub fn list_devices() -> Vec<String> {
        let count = unsafe { midiInGetNumDevs() };
        (0..count)
            .map(|id| device_name(id as usize).unwrap_or_else(|| format!("<device {id}>")))
            .collect()
    }

    fn device_name(id: usize) -> Option<String> {
        let mut caps = MidiInCapsW {
            manufacturer_id: 0,
            product_id: 0,
            driver_version: 0,
            name: [0; 32],
            support: 0,
        };
        let result =
            unsafe { midiInGetDevCapsW(id, &mut caps, std::mem::size_of::<MidiInCapsW>() as u32) };
        if result != 0 {
            return None;
        }
        let end = caps.name.iter().position(|&c| c == 0).unwrap_or(32);
        Some(String::from_utf16_lossy(&caps.name[..end]))
    }

    pub struct Input {
        pub name: String,
        shutdown: Arc<AtomicBool>,
        worker: Option<JoinHandle<()>>,
    }

    impl Input {
        pub fn open(wanted: &str, bytes: Sender<Vec<u8>>) -> Result<Self, String> {
            let names = list_devices();
            let needle = wanted.to_ascii_lowercase();
            let Some(index) = names
                .iter()
                .position(|n| n.to_ascii_lowercase().contains(&needle))
            else {
                return Err(format!(
                    "no MIDI input device matches '{wanted}'; available: {}",
                    if names.is_empty() {
                        "(none)".to_string()
                    } else {
                        names.join(", ")
                    }
                ));
            };
            let name = names[index].clone();
            let shutdown = Arc::new(AtomicBool::new(false));
            let worker_shutdown = Arc::clone(&shutdown);
            let (ready_tx, ready_rx) = std::sync::mpsc::channel::<Result<(), String>>();
            let worker = std::thread::Builder::new()
                .name("external-midi-in".into())
                .spawn(move || worker_main(index as u32, bytes, worker_shutdown, ready_tx))
                .map_err(|e| format!("cannot spawn MIDI input thread: {e}"))?;
            match ready_rx.recv() {
                Ok(Ok(())) => Ok(Self {
                    name,
                    shutdown,
                    worker: Some(worker),
                }),
                Ok(Err(message)) => {
                    let _ = worker.join();
                    Err(message)
                }
                Err(_) => Err("MIDI input thread died during open".into()),
            }
        }
    }

    impl Drop for Input {
        fn drop(&mut self) {
            self.shutdown.store(true, Ordering::SeqCst);
            if let Some(worker) = self.worker.take() {
                let _ = worker.join();
            }
        }
    }

    /// One prepared SysEx buffer; boxed so the header and data
    /// addresses stay stable while WinMM owns them.
    struct LongBuffer {
        header: Box<MidiHdr>,
        data: Box<[u8]>,
    }

    fn worker_main(
        device_id: u32,
        bytes: Sender<Vec<u8>>,
        shutdown: Arc<AtomicBool>,
        ready: Sender<Result<(), String>>,
    ) {
        let (event_tx, event_rx) = sync_channel::<Event>(1024);
        // Boxed so the callback instance pointer never moves; dropped
        // only after midiInClose below.
        let event_tx = Box::new(event_tx);
        let mut handle: *mut c_void = std::ptr::null_mut();
        let result = unsafe {
            midiInOpen(
                &mut handle,
                device_id,
                midi_in_callback as usize,
                &*event_tx as *const SyncSender<Event> as usize,
                CALLBACK_FUNCTION,
            )
        };
        if result != 0 || handle.is_null() {
            let _ = ready.send(Err(format!(
                "midiInOpen failed for device {device_id} (MMRESULT {result})"
            )));
            return;
        }
        let header_size = std::mem::size_of::<MidiHdr>() as u32;
        let mut buffers: Vec<LongBuffer> = (0..LONG_BUFFER_COUNT)
            .map(|index| {
                let mut data = vec![0u8; LONG_BUFFER_SIZE].into_boxed_slice();
                let header = Box::new(MidiHdr {
                    data: data.as_mut_ptr(),
                    buffer_length: LONG_BUFFER_SIZE as u32,
                    bytes_recorded: 0,
                    user: index,
                    flags: 0,
                    next: std::ptr::null_mut(),
                    reserved: 0,
                    offset: 0,
                    reserved2: [0; 8],
                });
                LongBuffer { header, data }
            })
            .collect();
        for buffer in &mut buffers {
            unsafe {
                midiInPrepareHeader(handle, &mut *buffer.header, header_size);
                midiInAddBuffer(handle, &mut *buffer.header, header_size);
            }
        }
        let result = unsafe { midiInStart(handle) };
        if result != 0 {
            let _ = ready.send(Err(format!(
                "midiInStart failed for device {device_id} (MMRESULT {result})"
            )));
            unsafe {
                midiInReset(handle);
                for buffer in &mut buffers {
                    midiInUnprepareHeader(handle, &mut *buffer.header, header_size);
                }
                midiInClose(handle);
            }
            return;
        }
        let _ = ready.send(Ok(()));
        while !shutdown.load(Ordering::SeqCst) {
            let event = match event_rx.recv_timeout(Duration::from_millis(50)) {
                Ok(event) => event,
                Err(_) => continue,
            };
            match event {
                Event::Short(packed) => {
                    let status = (packed & 0xFF) as u8;
                    let length = short_message_length(status);
                    let message: Vec<u8> = (0..length).map(|i| (packed >> (8 * i)) as u8).collect();
                    if bytes.send(message).is_err() {
                        break;
                    }
                }
                Event::Long(index) | Event::LongError(index) => {
                    if let Some(buffer) = buffers.get_mut(index) {
                        let recorded =
                            (buffer.header.bytes_recorded as usize).min(buffer.data.len());
                        if recorded > 0 && bytes.send(buffer.data[..recorded].to_vec()).is_err() {
                            break;
                        }
                        buffer.header.bytes_recorded = 0;
                        // Requeue for the next SysEx chunk. After a
                        // reset this may fail; shutdown handles that.
                        unsafe {
                            midiInAddBuffer(handle, &mut *buffer.header, header_size);
                        }
                    }
                }
            }
        }
        unsafe {
            midiInStop(handle);
            midiInReset(handle);
            for buffer in &mut buffers {
                midiInUnprepareHeader(handle, &mut *buffer.header, header_size);
            }
            midiInClose(handle);
        }
        // event_tx drops here, after the device is closed.
    }
}

#[cfg(not(windows))]
mod platform {
    use std::sync::mpsc::Sender;

    pub fn list_devices() -> Vec<String> {
        Vec::new()
    }

    pub struct Input {
        pub name: String,
    }

    impl Input {
        pub fn open(wanted: &str, bytes: Sender<Vec<u8>>) -> Result<Self, String> {
            // Headless validation: replay a raw byte file once.
            if let Some(path) = std::env::var_os("RETROX68K_MIDI_IN_FILE") {
                if let Ok(data) = std::fs::read(&path) {
                    let _ = bytes.send(data);
                }
            }
            Ok(Self {
                name: format!("stub (no external MIDI input on this platform; wanted '{wanted}')"),
            })
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn short_message_lengths_follow_status() {
        assert_eq!(short_message_length(0x90), 3);
        assert_eq!(short_message_length(0xB0), 3);
        assert_eq!(short_message_length(0xC0), 2);
        assert_eq!(short_message_length(0xD0), 2);
        assert_eq!(short_message_length(0xE0), 3);
        assert_eq!(short_message_length(0xF1), 2);
        assert_eq!(short_message_length(0xF2), 3);
        assert_eq!(short_message_length(0xF6), 1);
        assert_eq!(short_message_length(0xF8), 1);
        assert_eq!(short_message_length(0xFE), 1);
    }

    #[test]
    fn stub_opens_and_drains_nothing_without_file() {
        // SAFETY of the test environment: the variable is only read at
        // open; other tests do not set it.
        let mut input = ExternalMidiIn::open("USB MIDI").expect("stub opens");
        let mut buffer = [0u8; 16];
        if std::env::var_os("RETROX68K_MIDI_IN_FILE").is_none() {
            assert_eq!(input.drain_into(&mut buffer), 0);
        }
        input.discard();
        assert_eq!(input.dropped_bytes(), 0);
    }
}
