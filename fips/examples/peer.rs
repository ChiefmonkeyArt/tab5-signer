//! Two-node check without the app:
//!   peer <nsec-hex> <daemon-xonly-hex> <host:port> [<to-xonly-hex> <bytes>...]
//!   peer keygen
//! Without a target it listens and prints each message (length + sha-ish
//! prefix). With one it sends a message of <bytes> bytes and exits 0 when
//! every fragment was acknowledged.

use std::time::Duration;

fn hex32(s: &str) -> [u8; 32] {
    let mut out = [0u8; 32];
    assert_eq!(s.len(), 64, "need 64 hex chars");
    for i in 0..32 {
        out[i] = u8::from_str_radix(&s[2 * i..2 * i + 2], 16).expect("hex");
    }
    out
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    if a.len() == 2 && a[1] == "keygen" {
        // Random test identity: "<secret-hex> <xonly-pub-hex>".
        loop {
            let mut s = [0u8; 32];
            use std::io::Read;
            std::fs::File::open("/dev/urandom").unwrap().read_exact(&mut s).unwrap();
            if let Some(x) = t5fips::x_only(&s) {
                println!("{} {}", hex(&s), hex(&x));
                return;
            }
        }
    }
    if a.len() < 4 {
        eprintln!("usage: peer <nsec> <daemon-pub> <host:port> [<to> <bytes>]");
        std::process::exit(2);
    }
    let nsec = hex32(&a[1]);
    let me = t5fips::x_only(&nsec).unwrap();
    println!("pubkey {}", hex(&me));
    let rt = t5fips::Runtime::start(
        nsec,
        hex32(&a[2]),
        &a[3],
        Box::new(|from, data| {
            println!("recv {} bytes from {} first={:?}", data.len(), hex(&from), &data[..data.len().min(8)]);
        }),
    )
    .expect("start");
    for _ in 0..200 {
        if rt.state() == t5fips::STATE_UP {
            break;
        }
        std::thread::sleep(Duration::from_millis(50));
    }
    println!("state {}", rt.state());
    if a.len() >= 6 {
        // Each further argument is a message size, sent in turn.
        let to = hex32(&a[4]);
        let mut all = true;
        for s in &a[5..] {
            let n: usize = s.parse().unwrap();
            let data: Vec<u8> = (0..n).map(|i| (i * 7) as u8).collect();
            let t = std::time::Instant::now();
            let ok = rt.send(to, &data, Duration::from_secs(20));
            println!("send {} bytes ok={} in {:?}", n, ok, t.elapsed());
            all &= ok;
        }
        rt.stop();
        std::process::exit(if all { 0 } else { 1 });
    }
    loop {
        std::thread::sleep(Duration::from_secs(1));
    }
}
