//! Message framing on top of FSP data messages.
//!
//! A leaf's link frame has to fit the microfips Node's 256-byte frame
//! buffer (send_session_datagram), which leaves room for roughly 140 bytes
//! of application data per FSP datagram. Nostr events are larger, so a message is split into numbered fragments and each one is
//! acknowledged before the next is sent (stop-and-wait). Slow, but simple,
//! and it works over any FIPS path.
//!
//! Frame layout (10-byte header):
//!   0..2  b"T5"
//!   2     version (1)
//!   3     kind: 1 fragment, 2 ack
//!   4..8  message id (LE)
//!   8     fragment index
//!   9     fragment count
//!   10..  fragment bytes (fragments only)

pub const MAGIC: &[u8; 2] = b"T5";
pub const VERSION: u8 = 1;
pub const KIND_FRAG: u8 = 1;
pub const KIND_ACK: u8 = 2;
pub const HEADER: usize = 10;
/// Fragment payload. Session datagram: 35 (addresses) + 12 (FSP header)
/// + 6 (inner header) + 10 (ours) + 120 + 16 (tag) = 199 bytes. The link
/// frame around it adds about 40 more, inside the Node's 256-byte buffer.
pub const CHUNK: usize = 120;
pub const MAX_FRAGS: usize = 255;
pub const MAX_MESSAGE: usize = CHUNK * MAX_FRAGS;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Header {
    pub kind: u8,
    pub id: u32,
    pub idx: u8,
    pub total: u8,
}

pub fn parse(b: &[u8]) -> Option<(Header, &[u8])> {
    if b.len() < HEADER || &b[0..2] != MAGIC || b[2] != VERSION {
        return None;
    }
    let h = Header {
        kind: b[3],
        id: u32::from_le_bytes([b[4], b[5], b[6], b[7]]),
        idx: b[8],
        total: b[9],
    };
    if h.total == 0 || h.idx >= h.total {
        return None;
    }
    if h.kind != KIND_FRAG && h.kind != KIND_ACK {
        return None;
    }
    Some((h, &b[HEADER..]))
}

/// Writes a header plus `body` into `out`, returning the length.
pub fn write(h: Header, body: &[u8], out: &mut [u8]) -> Option<usize> {
    let n = HEADER + body.len();
    if out.len() < n {
        return None;
    }
    out[0..2].copy_from_slice(MAGIC);
    out[2] = VERSION;
    out[3] = h.kind;
    out[4..8].copy_from_slice(&h.id.to_le_bytes());
    out[8] = h.idx;
    out[9] = h.total;
    out[HEADER..n].copy_from_slice(body);
    Some(n)
}

pub fn frag_count(len: usize) -> usize {
    len.div_ceil(CHUNK).max(1)
}

pub fn chunk(data: &[u8], idx: usize) -> &[u8] {
    let a = (idx * CHUNK).min(data.len());
    let b = (a + CHUNK).min(data.len());
    &data[a..b]
}

/// Reassembles one message at a time from one sender. Fragments must
/// arrive in order (the sender waits for each ack); a repeated fragment is
/// acknowledged again but stored once.
#[derive(Default)]
pub struct Reassembly {
    id: u32,
    next: usize,
    total: usize,
    buf: Vec<u8>,
    /// Recently completed ids, so a retransmitted last fragment (lost ack)
    /// does not deliver the message twice.
    done: Vec<u32>,
}

pub enum Accept {
    /// Acknowledge, nothing complete yet.
    Ack,
    /// Acknowledge; this fragment completed a message.
    Complete(Vec<u8>),
    /// Out of order: do not acknowledge, the sender will retry.
    Drop,
}

impl Reassembly {
    pub fn accept(&mut self, h: Header, body: &[u8]) -> Accept {
        if self.done.contains(&h.id) {
            return Accept::Ack;
        }
        if h.idx == 0 && (h.id != self.id || self.next != 1 || self.total == 0) {
            // A new message (or a restart of the current one).
            self.id = h.id;
            self.next = 0;
            self.total = h.total as usize;
            self.buf.clear();
        }
        if h.id != self.id || h.total as usize != self.total {
            return Accept::Drop;
        }
        let idx = h.idx as usize;
        if idx + 1 == self.next {
            return Accept::Ack; // duplicate of the last fragment
        }
        if idx != self.next {
            return Accept::Drop;
        }
        self.buf.extend_from_slice(body);
        self.next += 1;
        if self.next < self.total {
            return Accept::Ack;
        }
        self.done.push(h.id);
        if self.done.len() > 16 {
            self.done.remove(0);
        }
        self.total = 0;
        self.next = 0;
        Accept::Complete(core::mem::take(&mut self.buf))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn frags(id: u32, data: &[u8]) -> Vec<Vec<u8>> {
        let n = frag_count(data.len());
        (0..n)
            .map(|i| {
                let mut out = vec![0u8; HEADER + CHUNK];
                let h = Header { kind: KIND_FRAG, id, idx: i as u8, total: n as u8 };
                let len = write(h, chunk(data, i), &mut out).unwrap();
                out.truncate(len);
                out
            })
            .collect()
    }

    #[test]
    fn round_trip_with_duplicates() {
        let data: Vec<u8> = (0..1234u32).map(|i| i as u8).collect();
        let mut r = Reassembly::default();
        let fs = frags(7, &data);
        assert_eq!(fs.len(), 11);
        let mut got = None;
        for (i, f) in fs.iter().enumerate() {
            let (h, b) = parse(f).unwrap();
            match r.accept(h, b) {
                Accept::Complete(m) => got = Some(m),
                Accept::Ack => {}
                Accept::Drop => panic!("drop at {i}"),
            }
            // Every fragment arrives twice (lost acks).
            let (h, b) = parse(f).unwrap();
            assert!(matches!(r.accept(h, b), Accept::Ack));
        }
        assert_eq!(got.unwrap(), data);
    }

    #[test]
    fn out_of_order_is_dropped() {
        let data = vec![1u8; 450];
        let fs = frags(1, &data);
        let mut r = Reassembly::default();
        let (h, b) = parse(&fs[1]).unwrap();
        assert!(matches!(r.accept(h, b), Accept::Drop));
    }

    #[test]
    fn rejects_garbage() {
        assert!(parse(b"T5").is_none());
        assert!(parse(b"XX\x01\x01\0\0\0\0\0\x01").is_none());
        assert!(parse(b"T5\x01\x01\0\0\0\0\x02\x01").is_none()); // idx >= total
    }

    #[test]
    fn empty_message_is_one_fragment() {
        let fs = frags(3, b"");
        assert_eq!(fs.len(), 1);
        let mut r = Reassembly::default();
        let (h, b) = parse(&fs[0]).unwrap();
        assert!(matches!(r.accept(h, b), Accept::Complete(m) if m.is_empty()));
    }
}
