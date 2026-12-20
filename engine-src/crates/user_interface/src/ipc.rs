//! Host IPC for the RetroX68K swap window: a localhost TCP command
//! channel that lets the launcher inspect the floppy state of the
//! running session and drive the small swap window. That window is
//! a fallback now: a needed swap opens the F11 shell DISK page
//! inside the engine, and the window only pops up when the GUI
//! cannot draw the shell. Only floppy operations exist:
//! CD/HDD mount/eject answer `err unsupported` (an HDD image is
//! changed by stopping the game and swapping the file).
//!
//! The socket threads never touch the machine. Every authenticated
//! command line is queued over a channel and executed by the session on
//! its main loop at a safe point (see `Session::poll_ipc`), which sends
//! the reply back over a per-request channel.
//!
//! Protocol (UTF-8, one command per line, `\n` terminated, max 8192
//! bytes per line; paths must not contain a tab or a newline):
//!
//! ```text
//! auth <token>                  -> ok auth        (first line, required)
//! ping                          -> ok pong
//! status                        -> ok<TAB>boot<TAB>fd1<TAB>fd1<TAB><path|->
//!                                  <TAB>fd2<TAB><path|-><TAB>hdd1<TAB><path|->
//!                                  <TAB>hdd2<TAB><path|-><TAB>cd<TAB><path|->
//!                                  <TAB>show<TAB><count><TAB>paused<TAB><0|1>
//!                                  <TAB>fd1idx<TAB><-1|index><TAB>fd1total<TAB><n>
//!                                  <TAB>fd1next<TAB><path|-><TAB>fd2idx<TAB><-1|index>
//!                                  <TAB>fd2total<TAB><n><TAB>fd2next<TAB><path|->
//!                                  <TAB>swap<TAB><count><TAB>swapdrive<TAB><-1|0|1>
//!                                  <TAB>swapreason<TAB><none|eject|not-ready|missing>
//!                                  <TAB>autopaused<TAB><0|1>
//! next fd1|fd2                  -> ok next fd1 (next disk of the shared
//!                                  list; clears the automatic pause)
//!                                  or err no-next-disk ...
//! mount fd1|fd2 <path...>       -> ok mount fd1<TAB><path>
//! eject fd1|fd2                 -> ok eject fd1
//! mount|eject|next cd|hdd1|hdd2 -> err unsupported ...
//! pause                         -> ok pause (manual pause: guest stops,
//!                                  media flushed, MIDI panic)
//! resume                        -> ok resume (clears manual + automatic)
//! resume-auto                   -> ok resume-auto (clears only the
//!                                  automatic swap pause)
//! restart                       -> ok restart (hard reset, FD back to
//!                                  Disk1/Disk2, pauses cleared)
//! stop                          -> ok stop (ends the session; media
//!                                  flush on exit)
//! anything else                 -> err unknown-command ...
//! ```
//!
//! `swap` counts fallback auto-pops (the guest waiting for another
//! disk while the GUI cannot draw the F11 shell DISK page); the
//! launcher window shows itself when it changes, highlighting
//! `swapdrive`. A swap the shell DISK page handles does not count,
//! so the window stays down. `show` counts explicit show requests
//! (no GUI, no side bar).
//!
//! The server binds 127.0.0.1 on an ephemeral port and writes
//! `<port> <token>\n` to the port file given with `--ipc-port-file`.
//! The token comes from `--ipc-token` or is generated when absent, so
//! the launcher never has to put it on a command line: it passes only
//! the port file path to the engine and reads port + token back. The
//! port file is removed when the session ends.

use std::{
    io::{BufRead, BufReader, Read, Write},
    net::{TcpListener, TcpStream},
    path::PathBuf,
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering},
        mpsc::{Receiver, Sender, channel},
    },
    thread,
    time::{Duration, SystemTime, UNIX_EPOCH},
};

use common::{info, warn};

/// The longest command line the server accepts, in bytes.
const MAX_LINE_BYTES: u64 = 8192;
/// How long a connection may idle between lines before it is reaped.
const READ_TIMEOUT: Duration = Duration::from_secs(10);
/// How long a command waits for the session to execute it. The session
/// drains the queue every frame, so this only fires when the session
/// has ended or is stuck in a long guest step.
const REPLY_TIMEOUT: Duration = Duration::from_secs(5);

/// The IPC settings of a direct launch (`--ipc-port-file` /
/// `--ipc-token`). Without a port file no socket is opened at all.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct IpcOptions {
    /// The file the engine writes `<port> <token>` to after binding.
    pub port_file: PathBuf,
    /// The token the client must present, or `None` to generate one.
    pub token: Option<String>,
}

/// One authenticated command line waiting for the session, with the
/// channel its reply goes back on.
pub(crate) struct IpcRequest {
    /// The command line, without the trailing newline.
    pub(crate) line: String,
    reply: Sender<String>,
}

impl IpcRequest {
    /// Sends the reply line back to the client. A client that already
    /// hung up is not an error.
    pub(crate) fn reply(self, text: String) {
        let _ = self.reply.send(text);
    }
}

/// The running IPC server. Dropping it stops the accept loop and
/// removes the port file; connection threads are detached and end on
/// their read timeout or when the queue receiver is gone.
pub(crate) struct IpcServer {
    /// The queue the session drains at its safe point.
    pub(crate) requests: Receiver<IpcRequest>,
    shutdown: Arc<AtomicBool>,
    port_file: PathBuf,
    /// Latest status line, refreshed by the session every frame.
    /// status/ping answer from here on the socket thread, so a long
    /// guest step or boot warp never makes the mount window wait
    /// (or falsely report the engine unresponsive).
    status_snapshot: Arc<Mutex<String>>,
}

impl IpcServer {
    pub(crate) fn set_status_snapshot(&self, status: String) {
        if let Ok(mut slot) = self.status_snapshot.lock() {
            *slot = status;
        }
    }
}

impl Drop for IpcServer {
    fn drop(&mut self) {
        self.shutdown.store(true, Ordering::Relaxed);
        let _ = std::fs::remove_file(&self.port_file);
    }
}

/// Generates a 32-hex-digit token from the wall clock, the process id
/// and a counter. This only has to keep other local processes from
/// guessing the token of a localhost socket during one session; it is
/// not a credential store.
fn generate_token() -> String {
    use std::sync::atomic::AtomicU64;
    static COUNTER: AtomicU64 = AtomicU64::new(0);
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos() as u64)
        .unwrap_or(0);
    let mut state = nanos
        ^ (u64::from(std::process::id()) << 32)
        ^ COUNTER.fetch_add(0x9E37_79B9_7F4A_7C15, Ordering::Relaxed);
    let mut out = String::with_capacity(32);
    for _ in 0..2 {
        // splitmix64
        state = state.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = state;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^= z >> 31;
        out.push_str(&format!("{z:016x}"));
    }
    out
}

/// Writes `<port> <token>` to `port_file`, via a sibling temp file and
/// rename when possible so the launcher never reads a half-written
/// file.
fn write_port_file(port_file: &PathBuf, port: u16, token: &str) -> std::io::Result<()> {
    let text = format!("{port} {token}\n");
    let tmp = port_file.with_extension("tmp");
    if std::fs::write(&tmp, &text).is_ok() && std::fs::rename(&tmp, port_file).is_ok() {
        return Ok(());
    }
    let _ = std::fs::remove_file(&tmp);
    std::fs::write(port_file, text)
}

/// Starts the IPC server of `options`. Returns `None` (and logs a
/// warning) when the socket or the port file cannot be set up: the
/// game still runs, the mount window just never connects.
pub(crate) fn start(options: &IpcOptions) -> Option<IpcServer> {
    let listener = match TcpListener::bind(("127.0.0.1", 0)) {
        Ok(listener) => listener,
        Err(error) => {
            warn!("IPC: cannot bind 127.0.0.1: {error}; mount window disabled");
            return None;
        }
    };
    let port = match listener.local_addr() {
        Ok(addr) => addr.port(),
        Err(error) => {
            warn!("IPC: cannot read the bound port: {error}; mount window disabled");
            return None;
        }
    };
    let token = options
        .token
        .clone()
        .filter(|token| !token.is_empty())
        .unwrap_or_else(generate_token);
    if let Err(error) = write_port_file(&options.port_file, port, &token) {
        warn!(
            "IPC: cannot write the port file {}: {error}; mount window disabled",
            options.port_file.display()
        );
        return None;
    }
    if let Err(error) = listener.set_nonblocking(true) {
        warn!("IPC: cannot set the listener nonblocking: {error}; mount window disabled");
        let _ = std::fs::remove_file(&options.port_file);
        return None;
    }
    let (sender, requests) = channel::<IpcRequest>();
    let shutdown = Arc::new(AtomicBool::new(false));
    let accept_shutdown = Arc::clone(&shutdown);
    let status_snapshot = Arc::new(Mutex::new(String::new()));
    let accept_snapshot = Arc::clone(&status_snapshot);
    thread::Builder::new()
        .name("retrox68k-ipc-accept".to_owned())
        .spawn(move || accept_loop(listener, sender, token, accept_shutdown, accept_snapshot))
        .ok()?;
    info!(
        "IPC: mount window channel on 127.0.0.1:{port} (port file {})",
        options.port_file.display()
    );
    Some(IpcServer {
        requests,
        shutdown,
        port_file: options.port_file.clone(),
        status_snapshot,
    })
}

/// Accepts connections until shutdown. Each connection gets its own
/// thread; the accept loop itself only queues, never executes.
fn accept_loop(
    listener: TcpListener,
    sender: Sender<IpcRequest>,
    token: String,
    shutdown: Arc<AtomicBool>,
    status_snapshot: Arc<Mutex<String>>,
) {
    while !shutdown.load(Ordering::Relaxed) {
        match listener.accept() {
            Ok((stream, _addr)) => {
                // The listener is nonblocking for the accept loop.
                // On Windows an accepted socket can inherit that
                // mode: auth (already buffered) reads fine, then the
                // next read returns WouldBlock before the client has
                // sent its command and the connection was dropped as
                // "no connection" (Chang real machine, WSA 0). The
                // client socket must be plain blocking with timeouts.
                let _ = stream.set_nonblocking(false);
                let sender = sender.clone();
                let token = token.clone();
                let snapshot = Arc::clone(&status_snapshot);
                let _ = thread::Builder::new()
                    .name("retrox68k-ipc-client".to_owned())
                    .spawn(move || serve_client(stream, sender, token, snapshot));
            }
            Err(error) if error.kind() == std::io::ErrorKind::WouldBlock => {
                thread::sleep(Duration::from_millis(50));
            }
            Err(error) => {
                warn!("IPC: accept failed: {error}");
                thread::sleep(Duration::from_millis(200));
            }
        }
    }
}

/// Reads one line of at most [`MAX_LINE_BYTES`] bytes. Returns `None`
/// on EOF, timeout, invalid UTF-8 or an overlong line.
fn read_line(reader: &mut BufReader<TcpStream>) -> Option<String> {
    let mut line = String::new();
    // WouldBlock is not EOF: a nonblocking accepted socket (Windows
    // inheritance, see accept_loop) or a client that pauses between
    // auth and its command must be waited out until READ_TIMEOUT,
    // never treated as a disconnect.
    let deadline = std::time::Instant::now() + READ_TIMEOUT;
    let read = loop {
        match reader.by_ref().take(MAX_LINE_BYTES).read_line(&mut line) {
            Ok(read) => break read,
            Err(error) if error.kind() == std::io::ErrorKind::WouldBlock => {
                if std::time::Instant::now() >= deadline {
                    return None;
                }
                thread::sleep(Duration::from_millis(10));
            }
            Err(_) => return None,
        }
    };
    if read == 0 {
        return None;
    }
    // A full buffer without a newline is an overlong line, not a
    // command: refuse it instead of executing a truncated path.
    if read as u64 >= MAX_LINE_BYTES && !line.ends_with('\n') {
        return None;
    }
    let line = line.trim_end_matches(['\r', '\n']).to_owned();
    Some(line)
}

/// Serves one connection: the `auth` line first, then command lines
/// queued to the session one at a time (the reply is awaited before
/// the next line is read, so commands stay in order).
fn serve_client(
    stream: TcpStream,
    sender: Sender<IpcRequest>,
    token: String,
    status_snapshot: Arc<Mutex<String>>,
) {
    let _ = stream.set_read_timeout(Some(READ_TIMEOUT));
    let _ = stream.set_nodelay(true);
    let Ok(mut writer) = stream.try_clone() else {
        return;
    };
    let mut reader = BufReader::new(stream);
    let authed = read_line(&mut reader).is_some_and(|line| {
        line.strip_prefix("auth ")
            .is_some_and(|given| given == token)
    });
    if !authed {
        let _ = writer.write_all(b"err auth\n");
        return;
    }
    if writer.write_all(b"ok auth\n").is_err() {
        return;
    }
    while let Some(line) = read_line(&mut reader) {
        if line.is_empty() {
            continue;
        }
        // status/ping never queue behind a guest step: answer from
        // the snapshot the session refreshes every frame.
        if line == "ping" {
            if writer.write_all(b"ok pong\n").is_err() {
                return;
            }
            continue;
        }
        if line == "status" {
            let snapshot = status_snapshot
                .lock()
                .map(|slot| slot.clone())
                .unwrap_or_default();
            if !snapshot.is_empty() {
                if writer.write_all(snapshot.as_bytes()).is_err()
                    || writer.write_all(b"\n").is_err()
                {
                    return;
                }
                continue;
            }
            // No snapshot yet (session still starting): fall through
            // to the queue so the first status is the true one.
        }
        let (reply_sender, reply_receiver) = channel::<String>();
        let request = IpcRequest {
            line,
            reply: reply_sender,
        };
        if sender.send(request).is_err() {
            let _ = writer.write_all(b"err session-ended\n");
            return;
        }
        match reply_receiver.recv_timeout(REPLY_TIMEOUT) {
            Ok(reply) => {
                if writer.write_all(reply.as_bytes()).is_err() || writer.write_all(b"\n").is_err() {
                    return;
                }
            }
            Err(_) => {
                let _ = writer.write_all(b"err timeout waiting for the session\n");
                return;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use std::{
        io::{BufRead, BufReader, Write},
        net::TcpStream,
        path::PathBuf,
        time::Duration,
    };

    use super::{IpcOptions, generate_token, start};

    /// A unique temp port file path for one test.
    fn temp_port_file(tag: &str) -> PathBuf {
        std::env::temp_dir().join(format!(
            "retrox68k-ipc-test-{}-{tag}.port",
            std::process::id()
        ))
    }

    /// Connects to the server described by the port file and returns
    /// the stream plus its buffered reader.
    fn connect(port_file: &PathBuf) -> (TcpStream, BufReader<TcpStream>, String) {
        let text = std::fs::read_to_string(port_file).expect("port file written");
        let mut parts = text.split_whitespace();
        let port: u16 = parts.next().expect("port").parse().expect("port number");
        let token = parts.next().expect("token").to_owned();
        let stream = TcpStream::connect(("127.0.0.1", port)).expect("connect");
        stream
            .set_read_timeout(Some(Duration::from_secs(5)))
            .expect("timeout");
        let reader = BufReader::new(stream.try_clone().expect("clone"));
        (stream, reader, token)
    }

    fn read_reply(reader: &mut BufReader<TcpStream>) -> String {
        let mut line = String::new();
        reader.read_line(&mut line).expect("read reply");
        line.trim_end().to_owned()
    }

    #[test]
    fn generated_tokens_are_32_hex_digits_and_differ() {
        let a = generate_token();
        let b = generate_token();
        assert_eq!(a.len(), 32);
        assert!(a.chars().all(|c| c.is_ascii_hexdigit()));
        assert_ne!(a, b);
    }

    #[test]
    fn auth_is_required_and_commands_queue_to_the_session() {
        let port_file = temp_port_file("auth");
        let server = start(&IpcOptions {
            port_file: port_file.clone(),
            token: Some("test-token".to_owned()),
        })
        .expect("server starts");

        // Wrong token: refused and closed.
        let (mut stream, mut reader, _token) = connect(&port_file);
        stream.write_all(b"auth wrong\n").expect("write");
        assert_eq!(read_reply(&mut reader), "err auth");
        drop(stream);
        drop(reader);

        // Right token: the command is queued, not executed here; the
        // test plays the session and replies.
        let (mut stream, mut reader, token) = connect(&port_file);
        assert_eq!(token, "test-token");
        stream
            .write_all(format!("auth {token}\nstatus\n").as_bytes())
            .expect("write");
        assert_eq!(read_reply(&mut reader), "ok auth");
        let request = server
            .requests
            .recv_timeout(Duration::from_secs(5))
            .expect("queued request");
        assert_eq!(request.line, "status");
        request.reply("ok\tboot\tfd1".to_owned());
        assert_eq!(read_reply(&mut reader), "ok\tboot\tfd1");

        drop(server);
        assert!(!port_file.exists(), "port file removed on drop");
    }

    #[test]
    fn delayed_command_after_auth_and_snapshot_status_are_immediate() {
        let port_file = temp_port_file("delayed");
        let server = start(&IpcOptions {
            port_file: port_file.clone(),
            token: Some("test-token".to_owned()),
        })
        .expect("server starts");
        server.set_status_snapshot(
            "ok\tboot\thdd1\tfd1\tDisk1.dim\tfd2\tDisk2.dim\thdd1\tgame.hdf\thdd2\thost.hdf\tcd\t-\tshow\t3\tpaused\t0"
                .to_owned(),
        );
        let (mut stream, mut reader, token) = connect(&port_file);
        stream
            .write_all(format!("auth {token}\n").as_bytes())
            .expect("auth");
        assert_eq!(read_reply(&mut reader), "ok auth");
        // The real mount child only sends the command after reading
        // "ok auth"; on Windows this gap hit the nonblocking race.
        std::thread::sleep(Duration::from_millis(250));
        let started = std::time::Instant::now();
        stream.write_all(b"status\n").expect("status");
        let status = read_reply(&mut reader);
        assert!(status.contains("show\t3"), "{status}");
        assert!(started.elapsed() < Duration::from_secs(1));
        stream.write_all(b"ping\n").expect("ping");
        assert_eq!(read_reply(&mut reader), "ok pong");
        drop(server);
    }

    #[test]
    fn full_mount_command_set_queues_in_order() {
        let port_file = temp_port_file("commands");
        let server = start(&IpcOptions {
            port_file: port_file.clone(),
            token: Some("test-token".to_owned()),
        })
        .expect("server starts");
        let commands = [
            "pause",
            "mount fd1 C:\\GAME\\Disk3.dim",
            "eject fd2",
            "mount hdd2 C:\\GAME\\data.hdf",
            "eject hdd1",
            "restart",
            "resume",
            "stop",
        ];
        let (mut stream, mut reader, token) = connect(&port_file);
        stream
            .write_all(format!("auth {token}\n").as_bytes())
            .expect("auth");
        assert_eq!(read_reply(&mut reader), "ok auth");
        for command in commands {
            stream
                .write_all(format!("{command}\n").as_bytes())
                .expect("command");
            let request = server
                .requests
                .recv_timeout(Duration::from_secs(5))
                .expect("queued");
            assert_eq!(request.line, command);
            request.reply(format!("ok {command}"));
            assert_eq!(read_reply(&mut reader), format!("ok {command}"));
        }
        drop(server);
    }

    #[test]
    fn a_generated_token_lands_in_the_port_file() {
        let port_file = temp_port_file("generated");
        let server = start(&IpcOptions {
            port_file: port_file.clone(),
            token: None,
        })
        .expect("server starts");
        let (_stream, _reader, token) = connect(&port_file);
        assert_eq!(token.len(), 32);
        drop(server);
        assert!(!port_file.exists());
    }
}
