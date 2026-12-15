//! Host IPC for the RetroX68K mount window: a localhost TCP command
//! channel that lets the launcher inspect and change the removable media
//! of the running session (FD1 / FD2 / CD) without touching the game
//! window. HDD slots are reported but never ejected or replaced while
//! the guest runs (write-through images would corrupt).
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
//! mount fd1|fd2|cd <path...>    -> ok mount fd1<TAB><path>
//! eject fd1|fd2|cd              -> ok eject fd1
//! mount|eject hdd1|hdd2         -> err hdd-not-removable ...
//! anything else                 -> err unknown-command ...
//! ```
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
        Arc,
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
    thread::Builder::new()
        .name("retrox68k-ipc-accept".to_owned())
        .spawn(move || accept_loop(listener, sender, token, accept_shutdown))
        .ok()?;
    info!(
        "IPC: mount window channel on 127.0.0.1:{port} (port file {})",
        options.port_file.display()
    );
    Some(IpcServer {
        requests,
        shutdown,
        port_file: options.port_file.clone(),
    })
}

/// Accepts connections until shutdown. Each connection gets its own
/// thread; the accept loop itself only queues, never executes.
fn accept_loop(
    listener: TcpListener,
    sender: Sender<IpcRequest>,
    token: String,
    shutdown: Arc<AtomicBool>,
) {
    while !shutdown.load(Ordering::Relaxed) {
        match listener.accept() {
            Ok((stream, _addr)) => {
                let sender = sender.clone();
                let token = token.clone();
                let _ = thread::Builder::new()
                    .name("retrox68k-ipc-client".to_owned())
                    .spawn(move || serve_client(stream, sender, token));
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
    let read = reader
        .by_ref()
        .take(MAX_LINE_BYTES)
        .read_line(&mut line)
        .ok()?;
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
fn serve_client(stream: TcpStream, sender: Sender<IpcRequest>, token: String) {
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
