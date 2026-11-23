//! t5fips: the FIPS mesh transport for Torii Companion.
//!
//! Runs one microfips leaf node in its own thread. The node links to a FIPS
//! daemon over UDP (Noise link handshake + FMP), then:
//!   * answers FSP sessions from other nodes (the microfips responder) and
//!     hands complete messages to a C callback;
//!   * opens FSP sessions to other nodes on demand and sends messages to
//!     them, fragment by fragment, waiting for each acknowledgement.
//!
//! A node's FIPS address comes from its secp256k1 public key, so a Nostr
//! npub is a FIPS identity: peers are addressed by their x-only pubkey.
//!
//! The C API (see core/include/t5/fips.h) is deliberately small and
//! blocking; the app calls it from its own worker threads.

pub mod frame;

// MLS for Cordn rooms; its t5mls_* C functions are exported from this archive.
extern crate t5mls;

use std::collections::VecDeque;
use std::ffi::{c_char, c_void, CStr};
use std::net::{SocketAddr, ToSocketAddrs, UdpSocket};
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
use std::sync::mpsc;
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;

use embassy_futures::select::{select, Either};
use embassy_time::{Duration, Instant, Timer};
use microfips_core::fsp::{
    build_fsp_data_message, build_session_datagram_body, fsp_strip_inner_header,
    parse_fsp_encrypted_header, FspInitiatorSession, FspInitiatorState, FSP_MSG_DATA,
    SESSION_DATAGRAM_BODY_SIZE,
};
use microfips_core::identity::NodeAddr;
use microfips_core::{noise, wire};
use microfips_protocol::fsp_handler::{FspAppHandler, FspAppResult, FspDualHandler, PeerContext};
use microfips_protocol::node::{HandleResult, Node, NodeEvent, NodeHandler};
use microfips_protocol::transport::Transport;
use rand_core::{OsRng, RngCore};

use frame::{Accept, Header, Reassembly};

pub const STATE_OFF: i32 = 0;
pub const STATE_LINKING: i32 = 1;
pub const STATE_UP: i32 = 2;

/// How long one fragment waits for its ack before it is sent again.
const FRAG_RETRY_MS: u64 = 700;
/// FSP session setup is retried this often while waiting for the ack.
const SETUP_RETRY_MS: u64 = 1500;
/// Idle poll so queued sends start promptly. Cheap: the UDP receive loop
/// already wakes every millisecond.
const IDLE_POLL_MS: u64 = 5;
/// Node thread stack (release builds need under 16 KB).
const STACK_KB: usize = 32;
/// At most this many outbound sessions are kept.
const MAX_OUT: usize = 8;
/// At most this many inbound sessions (one per sender) are kept.
const MAX_IN: usize = 8;
/// Fragments in flight before waiting for acks.
const WINDOW: usize = 8;

// ---------------------------------------------------------------- helpers

fn debug_on() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("T5FIPS_DEBUG").is_some())
}

macro_rules! dbg_log {
    ($($t:tt)*) => {
        if debug_on() {
            eprintln!("[t5fips] {}", format!($($t)*));
        }
    };
}

pub fn x_only(secret: &[u8; 32]) -> Option<[u8; 32]> {
    let p = noise::ecdh_pubkey(secret).ok()?;
    noise::parity_normalize(&p)[1..].try_into().ok()
}

pub fn node_addr(x: &[u8; 32]) -> [u8; 16] {
    NodeAddr::from_pubkey_x(x).0
}

fn compressed(x: &[u8; 32]) -> [u8; 33] {
    let mut c = [0u8; 33];
    c[0] = 0x02;
    c[1..].copy_from_slice(x);
    c
}

fn random32() -> [u8; 32] {
    let mut b = [0u8; 32];
    OsRng.fill_bytes(&mut b);
    b
}

// -------------------------------------------------------------- transport

#[derive(Debug)]
pub struct UdpError;

struct Udp {
    socket: UdpSocket,
    peer: SocketAddr,
}

impl Transport for Udp {
    type Error = UdpError;

    async fn wait_ready(&mut self) -> Result<(), UdpError> {
        Ok(())
    }

    async fn send(&mut self, data: &[u8]) -> Result<(), UdpError> {
        self.socket.send_to(data, self.peer).map_err(|_| UdpError)?;
        Ok(())
    }

    async fn recv(&mut self, buf: &mut [u8]) -> Result<usize, UdpError> {
        // Non-blocking socket polled every millisecond: a blocking read
        // would starve the Node's timers (microfips #197).
        loop {
            match self.socket.recv_from(buf) {
                Ok((n, from)) if from == self.peer => return Ok(n),
                Ok(_) => continue, // not our daemon
                Err(ref e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                    Timer::after(Duration::from_millis(1)).await;
                }
                Err(_) => return Err(UdpError),
            }
        }
    }
}

// ---------------------------------------------------------------- inbound

/// Callback for a complete inbound message: sender x-only pubkey (32
/// bytes, all zero if unknown) and the message bytes.
pub type RecvFn = Box<dyn Fn([u8; 32], &[u8]) + Send>;

/// The responder's app handler: reassembles fragments and acknowledges
/// each one. Completed messages wait in `done` until the node handler
/// can attach the session's proven sender key.
#[derive(Default)]
struct Inbox {
    reasm: Reassembly,
    done: Vec<Vec<u8>>,
}

impl FspAppHandler for Inbox {
    fn on_fsp_message(
        &mut self,
        msg_type: u8,
        payload: &[u8],
        response: &mut [u8],
        _peer: &PeerContext,
    ) -> FspAppResult {
        if msg_type != FSP_MSG_DATA {
            return FspAppResult::None;
        }
        let Some((h, body)) = frame::parse(payload) else {
            return FspAppResult::None;
        };
        if h.kind != frame::KIND_FRAG {
            return FspAppResult::None;
        }
        dbg_log!("in: fragment {}/{} of {:08x}", h.idx + 1, h.total, h.id);
        match self.reasm.accept(h, body) {
            Accept::Drop => return FspAppResult::None,
            Accept::Ack => {}
            Accept::Complete(m) => self.done.push(m),
        }
        let ack = Header { kind: frame::KIND_ACK, ..h };
        match frame::write(ack, &[], response) {
            Some(len) => FspAppResult::Reply { msg_type: FSP_MSG_DATA, len },
            None => FspAppResult::None,
        }
    }
}

// --------------------------------------------------------------- outbound

struct Job {
    to: [u8; 32],
    id: u32,
    data: Vec<u8>,
    total: usize,
    /// Per fragment: acknowledged, and when it was last sent.
    acked: Vec<bool>,
    sent: Vec<Option<Instant>>,
    /// Acks seen for fragments sent after this one, and whether it was
    /// already resent early because of them (fast retransmit).
    later: Vec<u8>,
    fast: Vec<bool>,
    left: usize,
    deadline: Instant,
    reply: mpsc::Sender<bool>,
}

impl Job {
    fn new(to: [u8; 32], data: Vec<u8>, deadline: Instant, reply: mpsc::Sender<bool>) -> Self {
        let total = frame::frag_count(data.len());
        Self {
            to,
            id: OsRng.next_u32(),
            data,
            total,
            acked: vec![false; total],
            sent: vec![None; total],
            later: vec![0; total],
            fast: vec![false; total],
            left: total,
            deadline,
            reply,
        }
    }

    /// Records an ack. A fragment still unacknowledged after three later
    /// ones were acknowledged is taken as lost and resent once, at once.
    fn ack(&mut self, i: usize) {
        if self.acked[i] {
            return;
        }
        self.acked[i] = true;
        self.left -= 1;
        let Some(t) = self.sent[i] else { return };
        for j in 0..self.total {
            if self.acked[j] || self.fast[j] || !self.sent[j].is_some_and(|s| s < t) {
                continue;
            }
            self.later[j] += 1;
            if self.later[j] >= 3 {
                self.fast[j] = true;
                self.sent[j] = None;
            }
        }
    }

    /// The next fragment to send now: never sent, or its ack is overdue,
    /// with at most WINDOW fragments waiting for acks.
    fn next_due(&self, now: Instant) -> Option<usize> {
        let retry = Duration::from_millis(FRAG_RETRY_MS);
        let waiting = (0..self.total)
            .filter(|&i| !self.acked[i] && self.sent[i].is_some_and(|t| now < t + retry))
            .count();
        if waiting >= WINDOW {
            return None;
        }
        (0..self.total).find(|&i| !self.acked[i] && self.sent[i].is_none_or(|t| now >= t + retry))
    }
}

/// One inbound session, keyed by the sender's FIPS node address.
struct In {
    addr: [u8; 16],
    h: Box<FspDualHandler<Inbox, 2048>>,
    used: Instant,
}

struct Out {
    x: [u8; 32],
    addr: [u8; 16],
    fsp: FspInitiatorSession,
    epoch: [u8; 8],
    setup: Option<Vec<u8>>,
    setup_at: Option<Instant>,
    used: Instant,
}

impl Out {
    fn new(nsec: &[u8; 32], x: [u8; 32]) -> Option<Self> {
        let fsp = FspInitiatorSession::new(nsec, &random32(), &compressed(&x)).ok()?;
        let mut epoch = [0u8; 8];
        OsRng.fill_bytes(&mut epoch);
        Some(Self {
            x,
            addr: node_addr(&x),
            fsp,
            epoch,
            setup: None,
            setup_at: None,
            used: Instant::now(),
        })
    }
}

struct Shared {
    queue: Mutex<VecDeque<Job>>,
    state: AtomicI32,
    stop: AtomicBool,
}

struct T5Handler {
    nsec: [u8; 32],
    me: [u8; 16],
    daemon_x: [u8; 32],
    ins: Vec<In>,
    outs: Vec<Out>,
    job: Option<Job>,
    shared: Arc<Shared>,
    on_recv: RecvFn,
    up: bool,
}

impl T5Handler {
    fn out_index(&mut self, x: [u8; 32]) -> Option<usize> {
        if let Some(i) = self.outs.iter().position(|o| o.x == x) {
            return Some(i);
        }
        if self.outs.len() >= MAX_OUT {
            // Drop the least recently used session.
            let (i, _) = self.outs.iter().enumerate().min_by_key(|(_, o)| o.used)?;
            self.outs.remove(i);
        }
        self.outs.push(Out::new(&self.nsec, x)?);
        Some(self.outs.len() - 1)
    }

    fn finish(&mut self, ok: bool) {
        if let Some(j) = self.job.take() {
            if !ok {
                // Start the next attempt to this peer with a fresh session.
                self.outs.retain(|o| o.x != j.to);
            }
            let _ = j.reply.send(ok);
        }
    }

    /// Builds the next datagram for the current job, if one is due.
    fn drive(&mut self, resp: &mut [u8]) -> HandleResult {
        let now = Instant::now();
        if self.job.is_none() {
            self.job = self.shared.queue.lock().unwrap().pop_front();
        }
        let Some(job) = self.job.as_ref() else {
            return HandleResult::None;
        };
        if now >= job.deadline || !self.up {
            self.finish(false);
            return HandleResult::None;
        }
        let to = job.to;
        let Some(i) = self.out_index(to) else {
            self.finish(false);
            return HandleResult::None;
        };
        let me = self.me;
        let o = &mut self.outs[i];
        o.used = now;
        let body = build_session_datagram_body(&me, &o.addr);
        match o.fsp.state() {
            FspInitiatorState::Idle => {
                let mut buf = [0u8; 512];
                let Ok(n) = o.fsp.build_setup(&me, &o.addr, &mut buf) else {
                    self.finish(false);
                    return HandleResult::None;
                };
                let total = SESSION_DATAGRAM_BODY_SIZE + n;
                if total > resp.len() {
                    self.finish(false);
                    return HandleResult::None;
                }
                resp[..SESSION_DATAGRAM_BODY_SIZE].copy_from_slice(&body);
                resp[SESSION_DATAGRAM_BODY_SIZE..total].copy_from_slice(&buf[..n]);
                o.setup = Some(resp[..total].to_vec());
                o.setup_at = Some(now);
                HandleResult::SendDatagram(total)
            }
            FspInitiatorState::AwaitingAck | FspInitiatorState::AwaitingEstablished => {
                // Resend the identical setup bytes (the Noise state cannot
                // be rebuilt without new entropy).
                let due = o
                    .setup_at
                    .is_none_or(|t| now >= t + Duration::from_millis(SETUP_RETRY_MS));
                match (&o.setup, due) {
                    (Some(s), true) if o.fsp.state() == FspInitiatorState::AwaitingAck => {
                        resp[..s.len()].copy_from_slice(s);
                        o.setup_at = Some(now);
                        HandleResult::SendDatagram(s.len())
                    }
                    _ => HandleResult::None,
                }
            }
            FspInitiatorState::Established => {
                let job = self.job.as_mut().unwrap();
                let Some(idx) = job.next_due(now) else {
                    return HandleResult::None;
                };
                let Some((_, k_send)) = o.fsp.session_keys() else {
                    return HandleResult::None;
                };
                let h = Header {
                    kind: frame::KIND_FRAG,
                    id: job.id,
                    idx: idx as u8,
                    total: job.total as u8,
                };
                let mut plain = [0u8; frame::HEADER + frame::CHUNK];
                let Some(pn) = frame::write(h, frame::chunk(&job.data, idx), &mut plain)
                else {
                    return HandleResult::None;
                };
                let ctr = o.fsp.next_send_counter();
                let mut pkt = [0u8; 512];
                let Ok(n) = build_fsp_data_message(ctr, 0, &plain[..pn], &k_send, &mut pkt) else {
                    return HandleResult::None;
                };
                let total = SESSION_DATAGRAM_BODY_SIZE + n;
                if total > resp.len() {
                    return HandleResult::None;
                }
                resp[..SESSION_DATAGRAM_BODY_SIZE].copy_from_slice(&body);
                resp[SESSION_DATAGRAM_BODY_SIZE..total].copy_from_slice(&pkt[..n]);
                job.sent[idx] = Some(now);
                dbg_log!("out: fragment {}/{} ({} bytes)", idx + 1, job.total, total);
                HandleResult::SendDatagram(total)
            }
        }
    }

    /// Handles a datagram for one of our outbound sessions.
    fn on_out(&mut self, payload: &[u8], resp: &mut [u8]) -> HandleResult {
        if payload.len() <= SESSION_DATAGRAM_BODY_SIZE {
            return HandleResult::None;
        }
        let Ok(src): Result<[u8; 16], _> = payload[3..19].try_into() else {
            return HandleResult::None;
        };
        let Some(i) = self.outs.iter().position(|o| o.addr == src) else {
            return HandleResult::None;
        };
        let me = self.me;
        let o = &mut self.outs[i];
        let data = &payload[SESSION_DATAGRAM_BODY_SIZE..];
        dbg_log!("out: datagram phase {:#x} in state {:?}", data[0] & 0x0F, o.fsp.state());
        match (o.fsp.state(), data[0] & 0x0F) {
            (FspInitiatorState::AwaitingAck, 0x02) => {
                if let Err(e) = o.fsp.handle_ack(data) {
                    dbg_log!("session ack rejected: {:?}", e);
                    return HandleResult::None;
                }
                dbg_log!("session ack ok, sending msg3");
                let mut m3 = [0u8; 512];
                let Ok(n) = o.fsp.build_msg3(&o.epoch, &mut m3) else {
                    return HandleResult::None;
                };
                let total = SESSION_DATAGRAM_BODY_SIZE + n;
                if total > resp.len() {
                    return HandleResult::None;
                }
                let body = build_session_datagram_body(&me, &o.addr);
                resp[..SESSION_DATAGRAM_BODY_SIZE].copy_from_slice(&body);
                resp[SESSION_DATAGRAM_BODY_SIZE..total].copy_from_slice(&m3[..n]);
                // XK is done once msg3 is out; data may follow at once.
                HandleResult::SendDatagram(total)
            }
            (FspInitiatorState::Established, 0x00) => {
                let Some((flags, ctr, header, enc)) = parse_fsp_encrypted_header(data) else {
                    return HandleResult::None;
                };
                if flags & microfips_core::fsp::FLAG_UNENCRYPTED != 0 {
                    return HandleResult::None;
                }
                let Some((k_recv, _)) = o.fsp.session_keys() else {
                    return HandleResult::None;
                };
                let mut dec = [0u8; 512];
                let Ok(dl) = noise::aead_decrypt(&k_recv, ctr, header, enc, &mut dec) else {
                    return HandleResult::None;
                };
                let Some((_, mt, _, inner)) = fsp_strip_inner_header(&dec[..dl]) else {
                    return HandleResult::None;
                };
                if mt != FSP_MSG_DATA {
                    return HandleResult::None;
                }
                let Some((h, _)) = frame::parse(inner) else {
                    return HandleResult::None;
                };
                let x = o.x;
                if let Some(job) = self.job.as_mut() {
                    let i = h.idx as usize;
                    if h.kind == frame::KIND_ACK && job.to == x && h.id == job.id && i < job.total {
                        job.ack(i);
                        if job.left == 0 {
                            self.finish(true);
                        }
                        return self.drive(resp);
                    }
                }
                HandleResult::None
            }
            _ => HandleResult::None,
        }
    }

    /// Hands completed inbound messages to the app, with the sender key
    /// each session proved in its handshake.
    fn deliver_inbound(&mut self) {
        for i in &mut self.ins {
            if i.h.app.done.is_empty() {
                continue;
            }
            let from = i
                .h
                .fsp_session
                .initiator_pub()
                .and_then(|p| noise::parity_normalize(&p)[1..].try_into().ok())
                .unwrap_or([0u8; 32]);
            for m in std::mem::take(&mut i.h.app.done) {
                (self.on_recv)(from, &m);
            }
        }
    }

    /// The inbound session for a datagram's sender. A session setup from a
    /// new sender gets a fresh responder (dropping the least recently used
    /// one when full); other traffic only goes to an existing one.
    fn in_index(&mut self, payload: &[u8]) -> Option<usize> {
        if payload.len() <= SESSION_DATAGRAM_BODY_SIZE {
            return None;
        }
        let src: [u8; 16] = payload[3..19].try_into().ok()?;
        if let Some(i) = self.ins.iter().position(|r| r.addr == src) {
            return Some(i);
        }
        if payload[SESSION_DATAGRAM_BODY_SIZE] & 0x0F != 0x01 {
            return None;
        }
        if self.ins.len() >= MAX_IN {
            let (i, _) = self.ins.iter().enumerate().min_by_key(|(_, r)| r.used)?;
            self.ins.remove(i);
        }
        let mut h = FspDualHandler::<Inbox, 2048>::new_responder(
            self.nsec,
            random32(),
            [0u8; 8],
            Inbox::default(),
        );
        h.set_link_pubkey(self.daemon_x);
        self.ins.push(In { addr: src, h: Box::new(h), used: Instant::now() });
        Some(self.ins.len() - 1)
    }

    /// True when the current job has a fragment to send right now.
    fn send_due(&self) -> bool {
        let Some(job) = self.job.as_ref() else {
            return !self.shared.queue.lock().unwrap().is_empty();
        };
        let established = self
            .outs
            .iter()
            .any(|o| o.x == job.to && o.fsp.state() == FspInitiatorState::Established);
        established && job.next_due(Instant::now()).is_some()
    }
}

impl NodeHandler for T5Handler {
    async fn on_event(&mut self, event: NodeEvent) {
        match event {
            NodeEvent::HandshakeOk => {
                self.up = true;
                self.shared.state.store(STATE_UP, Ordering::SeqCst);
            }
            NodeEvent::Disconnected | NodeEvent::Error => {
                self.up = false;
                self.outs.clear();
                self.finish(false);
                self.shared.state.store(STATE_LINKING, Ordering::SeqCst);
            }
            _ => {}
        }
        for i in &mut self.ins {
            i.h.on_event_default(event);
        }
    }

    fn on_message(&mut self, msg_type: u8, payload: &[u8], resp: &mut [u8]) -> HandleResult {
        if msg_type == wire::MSG_SESSION_DATAGRAM {
            if let Some(i) = self.in_index(payload) {
                self.ins[i].used = Instant::now();
                let r = self.ins[i].h.on_message(msg_type, payload, resp);
                self.deliver_inbound();
                if r != HandleResult::None {
                    return r;
                }
            }
        }
        if msg_type == wire::MSG_SESSION_DATAGRAM {
            return self.on_out(payload, resp);
        }
        HandleResult::None
    }

    fn poll_at(&self) -> Option<Instant> {
        let now = Instant::now();
        if self.send_due() {
            return Some(now); // keep the window full
        }
        let soon = now + Duration::from_millis(IDLE_POLL_MS);
        Some(self.ins.iter().filter_map(|i| i.h.poll_at()).fold(soon, |a, t| a.min(t)))
    }

    fn on_tick(&mut self, resp: &mut [u8]) -> HandleResult {
        let now = Instant::now();
        for i in &mut self.ins {
            if i.h.poll_at().is_some_and(|t| now >= t) {
                let r = i.h.on_tick(resp);
                if r != HandleResult::None {
                    return r;
                }
            }
        }
        self.drive(resp)
    }
}

// ---------------------------------------------------------------- runtime

pub struct Runtime {
    shared: Arc<Shared>,
    thread: Option<JoinHandle<()>>,
    me_x: [u8; 32],
}

impl Runtime {
    /// Starts a leaf node that links to the daemon at `daemon` (host:port)
    /// whose static key is `daemon_x` (x-only).
    pub fn start(
        nsec: [u8; 32],
        daemon_x: [u8; 32],
        daemon: &str,
        on_recv: RecvFn,
    ) -> Result<Self, String> {
        let me_x = x_only(&nsec).ok_or("bad secret key")?;
        let peer = daemon
            .to_socket_addrs()
            .map_err(|e| format!("{daemon}: {e}"))?
            .next()
            .ok_or("no address")?;
        let bind = if peer.is_ipv6() { "[::]:0" } else { "0.0.0.0:0" };
        let socket = UdpSocket::bind(bind).map_err(|e| e.to_string())?;
        socket.set_nonblocking(true).map_err(|e| e.to_string())?;
        let shared = Arc::new(Shared {
            queue: Mutex::new(VecDeque::new()),
            state: AtomicI32::new(STATE_LINKING),
            stop: AtomicBool::new(false),
        });
        let sh = shared.clone();
        let thread = std::thread::Builder::new()
            .name("t5fips".into())
            // Noise handshakes (k256) need more than the Tab5's 16 KB pthread default.
            .stack_size(stack_bytes())
            .spawn(move || run(nsec, daemon_x, Udp { socket, peer }, sh, on_recv))
            .map_err(|e| e.to_string())?;
        Ok(Self { shared, thread: Some(thread), me_x })
    }

    pub fn state(&self) -> i32 {
        self.shared.state.load(Ordering::SeqCst)
    }

    pub fn pubkey(&self) -> [u8; 32] {
        self.me_x
    }

    /// Sends `data` to the node with x-only key `to`, blocking until every
    /// fragment is acknowledged or `timeout` passes.
    pub fn send(&self, to: [u8; 32], data: &[u8], timeout: std::time::Duration) -> bool {
        if data.len() > frame::MAX_MESSAGE || self.state() != STATE_UP || to == self.me_x {
            return false;
        }
        let (tx, rx) = mpsc::channel();
        let deadline = Instant::now() + Duration::from_millis(timeout.as_millis() as u64);
        let job = Job::new(to, data.to_vec(), deadline, tx);
        self.shared.queue.lock().unwrap().push_back(job);
        // The node thread always answers before the job deadline; the
        // extra second covers queueing behind another job.
        rx.recv_timeout(timeout + std::time::Duration::from_secs(1)).unwrap_or(false)
    }

    pub fn stop(mut self) {
        self.shared.stop.store(true, Ordering::SeqCst);
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

impl Drop for Runtime {
    fn drop(&mut self) {
        self.shared.stop.store(true, Ordering::SeqCst);
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

fn run(nsec: [u8; 32], daemon_x: [u8; 32], udp: Udp, shared: Arc<Shared>, on_recv: RecvFn) {
    let me = node_addr(&x_only(&nsec).unwrap());
    let mut handler = T5Handler {
        nsec,
        me,
        daemon_x,
        ins: Vec::new(),
        outs: Vec::new(),
        job: None,
        shared: shared.clone(),
        on_recv,
        up: false,
    };
    let mut node = Node::new(udp, OsRng, nsec, compressed(&daemon_x));
    node.set_raw_framing(true);
    let stop = shared.clone();
    block_on(async move {
        let stopped = async {
            while !stop.stop.load(Ordering::SeqCst) {
                Timer::after(Duration::from_millis(50)).await;
            }
        };
        match select(node.run(&mut handler), stopped).await {
            Either::First(never) => never,
            Either::Second(()) => {}
        }
        handler.finish(false);
        while let Some(j) = handler.shared.queue.lock().unwrap().pop_front() {
            let _ = j.reply.send(false);
        }
    });
    shared.state.store(STATE_OFF, Ordering::SeqCst);
}

/// Node thread stack. T5FIPS_STACK_KB overrides it (for measuring).
fn stack_bytes() -> usize {
    let kb = std::env::var("T5FIPS_STACK_KB").ok().and_then(|v| v.parse::<usize>().ok());
    kb.unwrap_or(STACK_KB) * 1024
}

/// Runs a future to completion on a fresh embassy std executor, the same
/// way microfips-sim does. One executor per node thread.
fn block_on<F: std::future::Future<Output = ()> + Send + 'static>(f: F) {
    use embassy_executor::Executor;
    use std::pin::Pin;

    let executor: &'static mut Executor = Box::leak(Box::new(Executor::new()));
    let done = Arc::new(AtomicBool::new(false));
    let d = done.clone();
    let boxed: Pin<Box<dyn std::future::Future<Output = ()> + Send>> = Box::pin(async move {
        f.await;
        d.store(true, Ordering::SeqCst);
    });

    #[embassy_executor::task(pool_size = 4)]
    async fn task(fut: Pin<Box<dyn std::future::Future<Output = ()> + Send>>) {
        fut.await
    }

    executor.run_until(
        |spawner| spawner.spawn(task(boxed).unwrap()),
        move || done.load(Ordering::SeqCst),
    );
}

// ------------------------------------------------------------------ C API

static RUNTIME: Mutex<Option<Runtime>> = Mutex::new(None);

pub type CRecv = extern "C" fn(ctx: *mut c_void, from: *const u8, data: *const u8, len: usize);

struct Ctx(*mut c_void);
// The caller promises the context outlives the node and is thread-safe.
unsafe impl Send for Ctx {}

/// Starts the node. `secret` is 32 bytes, `daemon_pub` the daemon's
/// 32-byte x-only key, `daemon` "host:port". Returns 0 on success.
///
/// # Safety
/// Pointers must be valid for the stated lengths; `daemon` a C string.
#[no_mangle]
pub unsafe extern "C" fn t5fips_start(
    secret: *const u8,
    daemon_pub: *const u8,
    daemon: *const c_char,
    on_recv: Option<CRecv>,
    ctx: *mut c_void,
) -> i32 {
    if secret.is_null() || daemon_pub.is_null() || daemon.is_null() {
        return -1;
    }
    let nsec: [u8; 32] = std::slice::from_raw_parts(secret, 32).try_into().unwrap();
    let dx: [u8; 32] = std::slice::from_raw_parts(daemon_pub, 32).try_into().unwrap();
    let Ok(addr) = CStr::from_ptr(daemon).to_str() else {
        return -1;
    };
    let ctx = Ctx(ctx);
    let cb: RecvFn = Box::new(move |from, data| {
        let c = &ctx;
        if let Some(f) = on_recv {
            f(c.0, from.as_ptr(), data.as_ptr(), data.len());
        }
    });
    let mut g = RUNTIME.lock().unwrap();
    if let Some(old) = g.take() {
        old.stop();
    }
    match Runtime::start(nsec, dx, addr, cb) {
        Ok(r) => {
            *g = Some(r);
            0
        }
        Err(_) => -2,
    }
}

/// Sends `len` bytes to x-only key `to` (32 bytes). Blocks until the peer
/// acknowledges every fragment (returns 1) or `timeout_ms` passes (0).
///
/// # Safety
/// `to` must point at 32 bytes and `data` at `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn t5fips_send(
    to: *const u8,
    data: *const u8,
    len: usize,
    timeout_ms: u32,
) -> i32 {
    if to.is_null() || (data.is_null() && len > 0) {
        return 0;
    }
    let to: [u8; 32] = std::slice::from_raw_parts(to, 32).try_into().unwrap();
    let data = if len == 0 { &[][..] } else { std::slice::from_raw_parts(data, len) };
    // Hold the lock only to borrow the runtime's queue, not for the send.
    let shared_send = {
        let g = RUNTIME.lock().unwrap();
        let Some(r) = g.as_ref() else {
            return 0;
        };
        if r.state() != STATE_UP || to == r.me_x || len > frame::MAX_MESSAGE {
            return 0;
        }
        r.shared.clone()
    };
    let (tx, rx) = mpsc::channel();
    let deadline = Instant::now() + Duration::from_millis(timeout_ms as u64);
    shared_send.queue.lock().unwrap().push_back(Job::new(to, data.to_vec(), deadline, tx));
    let wait = std::time::Duration::from_millis(timeout_ms as u64 + 1000);
    rx.recv_timeout(wait).unwrap_or(false) as i32
}

/// Link state: 0 off, 1 linking to the daemon, 2 up.
#[no_mangle]
pub extern "C" fn t5fips_state() -> i32 {
    RUNTIME.lock().unwrap().as_ref().map_or(STATE_OFF, |r| r.state())
}

/// Writes this node's 16-byte FIPS node address. Returns 0 if stopped.
///
/// # Safety
/// `out` must point at 16 writable bytes.
#[no_mangle]
pub unsafe extern "C" fn t5fips_node_addr(out: *mut u8) -> i32 {
    let g = RUNTIME.lock().unwrap();
    let Some(r) = g.as_ref() else {
        return 0;
    };
    if out.is_null() {
        return 0;
    }
    std::ptr::copy_nonoverlapping(node_addr(&r.me_x).as_ptr(), out, 16);
    1
}

/// Stops the node and waits for its thread.
#[no_mangle]
pub extern "C" fn t5fips_stop() {
    let r = RUNTIME.lock().unwrap().take();
    if let Some(r) = r {
        r.stop();
    }
}
