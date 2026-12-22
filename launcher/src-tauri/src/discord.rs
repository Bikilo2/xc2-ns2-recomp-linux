//! Discord Rich Presence while the game runs: "Playing Xenoblade Chronicles 2" with the elapsed time.
//!
//! Off by default, and no application id is built in. It runs only when the player sets an application id of their own
//! (`discord_app_id` in launcher.json, or the environment variable XC2_DISCORD_APP_ID); `"discord_app_id": "off"` keeps it off
//! even with the variable set. Nothing but a fixed
//! text and the start time is sent, no game data, no paths, no account details. A Discord that is not running is not an
//! error: the connection is retried while the game runs.
use std::io::{Read, Write};
use std::sync::mpsc::{channel, RecvTimeoutError, Sender};
use std::time::Duration;

const OP_HANDSHAKE: u32 = 0;
const OP_FRAME: u32 = 1;
const RETRY: Duration = Duration::from_secs(15);

trait Conn: Read + Write + Send {}
impl<T: Read + Write + Send> Conn for T {}

/// A running presence. Dropping it (the game ended) clears the status and closes the connection.
pub struct Presence {
    stop: Sender<()>,
}

impl Drop for Presence {
    fn drop(&mut self) {
        let _ = self.stop.send(());
    }
}

/// The id to use: `discord_app_id` from launcher.json ("off" switches the presence off), else XC2_DISCORD_APP_ID. Neither: off.
/// Only digits are an id: anything else (a stray word, a path) means "off".
pub fn app_id(configured: &str) -> Option<String> {
    pick_app_id(configured, &std::env::var("XC2_DISCORD_APP_ID").unwrap_or_default())
}

fn pick_app_id(configured: &str, env: &str) -> Option<String> {
    let configured = configured.trim();
    if configured.eq_ignore_ascii_case("off") {
        return None;
    }
    let id = if configured.is_empty() { env.trim() } else { configured };
    (!id.is_empty() && id.len() <= 24 && id.bytes().all(|b| b.is_ascii_digit())).then(|| id.to_string())
}

pub fn start(app_id: &str) -> Presence {
    let (tx, rx) = channel::<()>();
    let id = app_id.to_string();
    let started = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
    std::thread::spawn(move || {
        let mut conn: Option<Box<dyn Conn>> = None;
        loop {
            if conn.is_none() {
                conn = connect(&id).and_then(|mut c| set_activity(&mut c, Some(started)).then_some(c));
            }
            match rx.recv_timeout(RETRY) {
                Err(RecvTimeoutError::Timeout) => {
                    // a Discord that went away is noticed by the next write failing: reconnect on the next round
                    if let Some(c) = conn.as_mut() {
                        if !set_activity(c, Some(started)) {
                            conn = None;
                        }
                    }
                }
                _ => break,
            }
        }
        if let Some(mut c) = conn {
            set_activity(&mut c, None);
        }
    });
    Presence { stop: tx }
}

fn frame(op: u32, json: &str) -> Vec<u8> {
    let mut v = Vec::with_capacity(8 + json.len());
    v.extend_from_slice(&op.to_le_bytes());
    v.extend_from_slice(&(json.len() as u32).to_le_bytes());
    v.extend_from_slice(json.as_bytes());
    v
}

/// Reads one reply frame (and drops it); false when the connection is gone.
fn read_reply(c: &mut dyn Conn) -> bool {
    let mut head = [0u8; 8];
    if c.read_exact(&mut head).is_err() {
        return false;
    }
    let len = u32::from_le_bytes([head[4], head[5], head[6], head[7]]) as usize;
    if len > 1 << 20 {
        return false;
    }
    let mut body = vec![0u8; len];
    c.read_exact(&mut body).is_ok()
}

fn activity_json(started: Option<u64>) -> String {
    let pid = std::process::id();
    let nonce = format!("{:x}", std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_nanos()).unwrap_or(0));
    let activity = match started {
        Some(t) => format!(
            r#"{{"details":"Xenoblade Chronicles 2","state":"Nintendo Switch 2 Edition, native recompilation","timestamps":{{"start":{t}}}}}"#
        ),
        None => "null".to_string(),
    };
    format!(r#"{{"cmd":"SET_ACTIVITY","args":{{"pid":{pid},"activity":{activity}}},"nonce":"{nonce}"}}"#)
}

fn set_activity(c: &mut Box<dyn Conn>, started: Option<u64>) -> bool {
    c.write_all(&frame(OP_FRAME, &activity_json(started))).is_ok() && read_reply(c.as_mut())
}

fn handshake(c: &mut dyn Conn, id: &str) -> bool {
    c.write_all(&frame(OP_HANDSHAKE, &format!(r#"{{"v":1,"client_id":"{id}"}}"#))).is_ok() && read_reply(c)
}

#[cfg(unix)]
fn connect(id: &str) -> Option<Box<dyn Conn>> {
    use std::os::unix::net::UnixStream;
    let mut bases: Vec<std::path::PathBuf> = Vec::new();
    for var in ["XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP"] {
        if let Some(d) = std::env::var_os(var).map(std::path::PathBuf::from).filter(|p| p.is_absolute()) {
            bases.push(d.clone());
            if var == "XDG_RUNTIME_DIR" {
                // Flatpak and Snap keep the socket in a subfolder
                bases.push(d.join("app").join("com.discordapp.Discord"));
                bases.push(d.join("snap.discord"));
            }
        }
    }
    bases.push("/tmp".into());
    for base in bases {
        for n in 0..10 {
            if let Ok(s) = UnixStream::connect(base.join(format!("discord-ipc-{n}"))) {
                let _ = s.set_read_timeout(Some(Duration::from_secs(3)));
                let _ = s.set_write_timeout(Some(Duration::from_secs(3)));
                let mut c: Box<dyn Conn> = Box::new(s);
                if handshake(c.as_mut(), id) {
                    return Some(c);
                }
            }
        }
    }
    None
}

#[cfg(windows)]
fn connect(id: &str) -> Option<Box<dyn Conn>> {
    for n in 0..10 {
        if let Ok(f) = std::fs::OpenOptions::new().read(true).write(true).open(format!(r"\\.\pipe\discord-ipc-{n}")) {
            let mut c: Box<dyn Conn> = Box::new(f);
            if handshake(c.as_mut(), id) {
                return Some(c);
            }
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn frame_layout() {
        let f = frame(OP_HANDSHAKE, "{}");
        assert_eq!(f, [0, 0, 0, 0, 2, 0, 0, 0, b'{', b'}']);
    }

    #[test]
    fn app_id_accepts_digits_only() {
        assert_eq!(pick_app_id("1234567890123456789", "").as_deref(), Some("1234567890123456789"));
        assert_eq!(pick_app_id(" 42 ", "").as_deref(), Some("42"));
        assert_eq!(pick_app_id("abc", ""), None);
        assert_eq!(pick_app_id("12 34", ""), None);
        assert_eq!(pick_app_id("off", ""), None);
    }

    #[test]
    fn the_presence_is_off_unless_the_player_sets_an_id() {
        assert_eq!(pick_app_id("", ""), None, "no built-in application id");
        assert_eq!(pick_app_id("  ", "  "), None);
        assert_eq!(pick_app_id("", " 77 ").as_deref(), Some("77"), "XC2_DISCORD_APP_ID switches it on");
        assert_eq!(pick_app_id("42", "77").as_deref(), Some("42"), "launcher.json wins over the variable");
        assert_eq!(pick_app_id("off", "77"), None, "\"off\" wins over the variable");
        assert_eq!(pick_app_id("", "1234567890123456789012345"), None, "too long to be an id");
    }

    #[test]
    fn activity_is_valid_json_and_clears() {
        let a: serde_json::Value = serde_json::from_str(&activity_json(Some(7))).unwrap();
        assert_eq!(a["args"]["activity"]["timestamps"]["start"], 7);
        let c: serde_json::Value = serde_json::from_str(&activity_json(None)).unwrap();
        assert!(c["args"]["activity"].is_null());
    }

    #[cfg(unix)]
    #[test]
    fn talks_to_a_discord_socket() {
        use std::os::unix::net::UnixListener;
        let dir = std::env::temp_dir().join(format!("xc2-discord-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let sock = dir.join("discord-ipc-0");
        let _ = std::fs::remove_file(&sock);
        let l = UnixListener::bind(&sock).unwrap();
        std::env::set_var("XDG_RUNTIME_DIR", &dir);
        let server = std::thread::spawn(move || {
            let (mut s, _) = l.accept().unwrap();
            let mut seen = Vec::new();
            // handshake, SET_ACTIVITY, then the clearing SET_ACTIVITY when the presence is dropped
            for _ in 0..3 {
                let mut head = [0u8; 8];
                s.read_exact(&mut head).unwrap();
                let len = u32::from_le_bytes([head[4], head[5], head[6], head[7]]) as usize;
                let mut body = vec![0u8; len];
                s.read_exact(&mut body).unwrap();
                seen.push(String::from_utf8(body).unwrap());
                s.write_all(&frame(OP_FRAME, "{}")).unwrap();
            }
            seen
        });
        let p = start("123456789");
        std::thread::sleep(Duration::from_millis(300));
        drop(p);
        let seen = server.join().unwrap();
        assert!(seen[0].contains(r#""client_id":"123456789""#));
        assert!(seen[1].contains("Xenoblade Chronicles 2") && seen[1].contains("timestamps"));
        assert!(seen[2].contains(r#""activity":null"#));
        let _ = std::fs::remove_dir_all(&dir);
    }
}
