//! MLS for Torii Companion: one Cordn room member (Torii Teams) behind a C API.
//!
//! Wire formats follow Cordn (tested against its ts-mls client in
//! tools/cordn-interop and tests/cordn):
//! - suite MLS_128_DHKEMX25519_AES128GCM_SHA256_Ed25519, basic credential =
//!   the member's Nostr pubkey (hex, as UTF-8)
//! - key packages are published raw (no MLSMessage header); Welcomes arrive
//!   as MLSMessage
//! - every room message is sealed: 12-byte nonce || ChaCha20-Poly1305, keyed
//!   by the MLS exporter ("cordn", "group-payload", 32) of the epoch it was
//!   sent in. Commits are sealed under the epoch they start from.
//! - room metadata is group context extension 0xC04D
//!
//! All state (signing key, key package secrets, groups, recent payload keys)
//! lives in memory and is saved as one blob with `t5mls_save`; the firmware
//! keeps that blob in its sealed store. Results that carry several fields are
//! returned as small JSON objects.
use std::collections::BTreeMap;
use std::ffi::c_char;
use std::sync::{Arc, Mutex};

use chacha20poly1305::{aead::Aead, ChaCha20Poly1305, KeyInit};
use mls_rs::{
    client_builder::MlsConfig,
    error::MlsError,
    extension::ExtensionType,
    group::{CommitEffect, ReceivedMessage},
    identity::{
        basic::{BasicCredential, BasicIdentityProvider},
        SigningIdentity,
    },
    mls_rs_codec::{MlsDecode, MlsEncode},
    time::MlsTime,
    CipherSuite, CipherSuiteProvider, Client, CryptoProvider, ExtensionList, Group, GroupStateStorage,
    KeyPackageStorage, MlsMessage,
};
use mls_rs_core::{
    crypto::{SignaturePublicKey, SignatureSecretKey},
    group::{EpochRecord, GroupState},
    key_package::KeyPackageData,
};
use mls_rs_crypto_rustcrypto::RustCryptoProvider;
use zeroize::{Zeroize, Zeroizing};

const CS: CipherSuite = CipherSuite::CURVE25519_AES128;
const META: u16 = 0xC04D;
const EPOCHS_KEPT: usize = 3; // MLS epoch records and payload keys kept per group
const BLOB_MAGIC: &[u8; 8] = b"T5MLS\x00\x00\x01";

// ------------------------------------------------------------------ storage

#[derive(Default)]
struct GroupRec {
    state: Zeroizing<Vec<u8>>,
    epochs: BTreeMap<u64, Zeroizing<Vec<u8>>>,
}

#[derive(Default)]
struct Store {
    groups: BTreeMap<Vec<u8>, GroupRec>,
    kps: BTreeMap<Vec<u8>, Zeroizing<Vec<u8>>>, // ref -> encoded KeyPackageData
    keys: BTreeMap<Vec<u8>, BTreeMap<u64, [u8; 32]>>, // gid -> epoch -> payload key
}

impl Drop for Store {
    fn drop(&mut self) {
        for k in self.keys.values_mut() {
            for v in k.values_mut() {
                v.zeroize();
            }
        }
    }
}

#[derive(Clone, Default)]
struct Shared(Arc<Mutex<Store>>);

impl GroupStateStorage for Shared {
    type Error = std::convert::Infallible;
    fn state(&self, group_id: &[u8]) -> Result<Option<Zeroizing<Vec<u8>>>, Self::Error> {
        Ok(self.0.lock().unwrap().groups.get(group_id).map(|g| g.state.clone()))
    }
    fn epoch(&self, group_id: &[u8], epoch_id: u64) -> Result<Option<Zeroizing<Vec<u8>>>, Self::Error> {
        Ok(self.0.lock().unwrap().groups.get(group_id).and_then(|g| g.epochs.get(&epoch_id).cloned()))
    }
    fn write(&mut self, state: GroupState, inserts: Vec<EpochRecord>, updates: Vec<EpochRecord>) -> Result<(), Self::Error> {
        let mut s = self.0.lock().unwrap();
        let g = s.groups.entry(state.id.clone()).or_default();
        g.state = state.data;
        for e in inserts.into_iter().chain(updates) {
            g.epochs.insert(e.id, e.data);
        }
        while g.epochs.len() > EPOCHS_KEPT {
            let first = *g.epochs.keys().next().unwrap();
            g.epochs.remove(&first);
        }
        Ok(())
    }
    fn max_epoch_id(&self, group_id: &[u8]) -> Result<Option<u64>, Self::Error> {
        Ok(self.0.lock().unwrap().groups.get(group_id).and_then(|g| g.epochs.keys().next_back().copied()))
    }
}

impl KeyPackageStorage for Shared {
    type Error = std::convert::Infallible;
    fn delete(&mut self, id: &[u8]) -> Result<(), Self::Error> {
        self.0.lock().unwrap().kps.remove(id);
        Ok(())
    }
    fn insert(&mut self, id: Vec<u8>, pkg: KeyPackageData) -> Result<(), Self::Error> {
        let b = Zeroizing::new(pkg.mls_encode_to_vec().unwrap_or_default());
        self.0.lock().unwrap().kps.insert(id, b);
        Ok(())
    }
    fn get(&self, id: &[u8]) -> Result<Option<KeyPackageData>, Self::Error> {
        let s = self.0.lock().unwrap();
        Ok(s.kps.get(id).and_then(|b| KeyPackageData::mls_decode(&mut &b[..]).ok()))
    }
}

// ------------------------------------------------------------------ member

pub struct Member {
    identity: Vec<u8>,
    sig_sk: Zeroizing<Vec<u8>>,
    sig_pk: Vec<u8>,
    store: Shared,
    err: String,
}

type R<T> = Result<T, String>;
fn e<E: core::fmt::Debug>(what: &str) -> impl FnOnce(E) -> String + '_ {
    move |x| format!("{what}: {x:?}")
}

impl Member {
    fn new(identity: &[u8]) -> R<Member> {
        let cs = RustCryptoProvider::default().cipher_suite_provider(CS).ok_or("no cipher suite")?;
        let (sk, pk) = cs.signature_key_generate().map_err(e("key"))?;
        Ok(Member {
            identity: identity.to_vec(),
            sig_sk: Zeroizing::new(sk.as_bytes().to_vec()),
            sig_pk: pk.as_bytes().to_vec(),
            store: Shared::default(),
            err: String::new(),
        })
    }

    fn client(&self) -> Client<impl MlsConfig> {
        let cred = BasicCredential::new(self.identity.clone());
        Client::builder()
            .identity_provider(BasicIdentityProvider)
            .crypto_provider(RustCryptoProvider::default())
            .extension_type(ExtensionType::new(META))
            .key_package_repo(self.store.clone())
            .group_state_storage(self.store.clone())
            .signing_identity(
                SigningIdentity::new(cred.into_credential(), SignaturePublicKey::new(self.sig_pk.clone())),
                SignatureSecretKey::new(self.sig_sk.to_vec()),
                CS,
            )
            .build()
    }

    fn group(&self, gid: &[u8]) -> R<Group<impl MlsConfig>> {
        self.client().load_group(gid).map_err(|x| match x {
            MlsError::GroupNotFound => "not in this room".to_string(),
            x => format!("load: {x:?}"),
        })
    }

    fn remember_key<C: MlsConfig>(&self, g: &Group<C>) -> R<()> {
        let k = payload_key(g)?;
        let mut s = self.store.0.lock().unwrap();
        let m = s.keys.entry(g.group_id().to_vec()).or_default();
        m.insert(g.current_epoch(), k);
        while m.len() > EPOCHS_KEPT {
            let first = *m.keys().next().unwrap();
            if let Some(mut v) = m.remove(&first) {
                v.zeroize();
            }
        }
        Ok(())
    }

    fn key_package(&self, now: u64) -> R<(Vec<u8>, Vec<u8>)> {
        let m = self
            .client()
            .generate_key_package_message(ExtensionList::default(), ExtensionList::default(), Some(MlsTime::from(now)))
            .map_err(e("key package"))?;
        let b = m.mls_encode_to_vec().map_err(e("encode"))?;
        let cs = RustCryptoProvider::default().cipher_suite_provider(CS).ok_or("no cipher suite")?;
        let kp = m.into_key_package().ok_or("no key package")?;
        let r = kp.to_reference(&cs).map_err(e("ref"))?;
        Ok((b[4..].to_vec(), r.to_vec())) // raw KeyPackage, like Cordn
    }

    fn join(&self, welcome: &[u8], now: u64) -> R<Vec<u8>> {
        let w = MlsMessage::from_bytes(welcome).map_err(e("welcome"))?;
        let (mut g, _) = self.client().join_group(None, &w, Some(MlsTime::from(now))).map_err(e("join"))?;
        g.write_to_storage().map_err(e("store"))?;
        self.remember_key(&g)?;
        Ok(g.group_id().to_vec())
    }

    fn info(&self, gid: &[u8]) -> R<String> {
        let g = self.group(gid)?;
        let mut o = String::from("{\"epoch\":");
        o += &g.current_epoch().to_string();
        o += ",\"members\":[";
        for (i, m) in g.roster().members().iter().enumerate() {
            if i > 0 {
                o.push(',');
            }
            push_str(&mut o, &identity_of(&m.signing_identity));
        }
        o += "],\"me\":";
        o += &g.current_member_index().to_string();
        match meta(&g) {
            Some((name, desc, admins)) => {
                o += ",\"name\":";
                push_str(&mut o, &name);
                o += ",\"description\":";
                push_str(&mut o, &desc);
                o += ",\"admins\":[";
                for (i, a) in admins.iter().enumerate() {
                    if i > 0 {
                        o.push(',');
                    }
                    push_str(&mut o, a);
                }
                o.push(']');
            }
            None => o += ",\"name\":\"\",\"description\":\"\",\"admins\":[]",
        }
        o.push('}');
        Ok(o)
    }

    // Returns (json, application data).
    fn process(&self, gid: &[u8], sealed: &[u8], now: u64) -> R<(String, Vec<u8>)> {
        let mut g = self.group(gid)?;
        let keys: Vec<(u64, [u8; 32])> = {
            let s = self.store.0.lock().unwrap();
            let mut v: Vec<_> = s.keys.get(gid).map(|m| m.iter().map(|(a, b)| (*a, *b)).collect()).unwrap_or_default();
            v.reverse(); // newest first
            v
        };
        let mut raw = None;
        for (ep, k) in &keys {
            if let Some(r) = unseal(k, sealed) {
                raw = Some((*ep, r));
                break;
            }
        }
        let (ep, raw) = raw.ok_or("cannot open: not sealed for an epoch we know")?;
        let m = MlsMessage::from_bytes(&raw).map_err(e("message"))?;
        let got = g.process_incoming_message_with_time(m, MlsTime::from(now)).map_err(e("process"))?;
        let out = match got {
            ReceivedMessage::ApplicationMessage(a) => {
                let sender = g.member_at_index(a.sender_index).map(|m| identity_of(&m.signing_identity)).unwrap_or_default();
                let mut o = String::from("{\"type\":\"app\",\"epoch\":");
                o += &ep.to_string();
                o += ",\"sender\":";
                push_str(&mut o, &sender);
                o += ",\"aad\":";
                push_str(&mut o, &String::from_utf8_lossy(&a.authenticated_data));
                o.push('}');
                (o, a.data().to_vec())
            }
            ReceivedMessage::Commit(c) => {
                let committer = g.member_at_index(c.committer).map(|m| identity_of(&m.signing_identity)).unwrap_or_default();
                let removed = matches!(c.effect, CommitEffect::Removed { .. });
                let mut o = String::from("{\"type\":\"commit\",\"epoch\":");
                o += &g.current_epoch().to_string();
                o += ",\"committer\":";
                push_str(&mut o, &committer);
                o += if removed { ",\"removed\":true}" } else { ",\"removed\":false}" };
                (o, Vec::new())
            }
            ReceivedMessage::Proposal(_) => ("{\"type\":\"proposal\"}".into(), Vec::new()),
            other => (format!("{{\"type\":\"other\",\"what\":\"{}\"}}", kind_name(&other)), Vec::new()),
        };
        g.write_to_storage().map_err(e("store"))?;
        if out.0.starts_with("{\"type\":\"commit\"") {
            if out.0.ends_with("\"removed\":true}") {
                self.forget(gid);
            } else {
                self.remember_key(&g)?;
            }
        }
        Ok(out)
    }

    fn send(&self, gid: &[u8], data: &[u8], aad: &[u8]) -> R<Vec<u8>> {
        let mut g = self.group(gid)?;
        let k = payload_key(&g)?;
        let m = g.encrypt_application_message(data, aad.to_vec()).map_err(e("encrypt"))?;
        g.write_to_storage().map_err(e("store"))?;
        Ok(seal(&k, &m.mls_encode_to_vec().map_err(e("encode"))?))
    }

    // Self update: a commit with a fresh leaf key (forward secrecy).
    fn update(&self, gid: &[u8]) -> R<Vec<u8>> {
        let mut g = self.group(gid)?;
        let k = payload_key(&g)?;
        let c = g.commit_builder().build().map_err(e("commit"))?;
        g.apply_pending_commit().map_err(e("apply"))?;
        g.write_to_storage().map_err(e("store"))?;
        self.remember_key(&g)?;
        Ok(seal(&k, &c.commit_message.mls_encode_to_vec().map_err(e("encode"))?))
    }

    fn forget(&self, gid: &[u8]) {
        let mut s = self.store.0.lock().unwrap();
        s.groups.remove(gid);
        if let Some(mut m) = s.keys.remove(gid) {
            for v in m.values_mut() {
                v.zeroize();
            }
        }
    }

    fn groups(&self) -> String {
        let s = self.store.0.lock().unwrap();
        let mut o = String::from("[");
        for (i, g) in s.groups.keys().enumerate() {
            if i > 0 {
                o.push(',');
            }
            push_str(&mut o, &String::from_utf8_lossy(g));
        }
        o.push(']');
        o
    }

    // ---- save / load: simple length-prefixed records
    fn save(&self) -> Zeroizing<Vec<u8>> {
        let s = self.store.0.lock().unwrap();
        let mut o = Zeroizing::new(Vec::new());
        o.extend_from_slice(BLOB_MAGIC);
        put(&mut o, &self.identity);
        put(&mut o, &self.sig_sk);
        put(&mut o, &self.sig_pk);
        put_u32(&mut o, s.kps.len() as u32);
        for (k, v) in &s.kps {
            put(&mut o, k);
            put(&mut o, v);
        }
        put_u32(&mut o, s.groups.len() as u32);
        for (k, g) in &s.groups {
            put(&mut o, k);
            put(&mut o, &g.state);
            put_u32(&mut o, g.epochs.len() as u32);
            for (id, d) in &g.epochs {
                o.extend_from_slice(&id.to_be_bytes());
                put(&mut o, d);
            }
            let keys = s.keys.get(k).cloned().unwrap_or_default();
            put_u32(&mut o, keys.len() as u32);
            for (id, key) in &keys {
                o.extend_from_slice(&id.to_be_bytes());
                o.extend_from_slice(key);
            }
        }
        o
    }

    fn load(b: &[u8]) -> Option<Member> {
        let mut r = Rd(b);
        if r.take(8)? != BLOB_MAGIC {
            return None;
        }
        let identity = r.var()?.to_vec();
        let sig_sk = Zeroizing::new(r.var()?.to_vec());
        let sig_pk = r.var()?.to_vec();
        let mut st = Store::default();
        for _ in 0..r.u32()? {
            let k = r.var()?.to_vec();
            st.kps.insert(k, Zeroizing::new(r.var()?.to_vec()));
        }
        for _ in 0..r.u32()? {
            let k = r.var()?.to_vec();
            let mut g = GroupRec { state: Zeroizing::new(r.var()?.to_vec()), epochs: BTreeMap::new() };
            for _ in 0..r.u32()? {
                let id = r.u64()?;
                g.epochs.insert(id, Zeroizing::new(r.var()?.to_vec()));
            }
            let mut keys = BTreeMap::new();
            for _ in 0..r.u32()? {
                let id = r.u64()?;
                keys.insert(id, r.take(32)?.try_into().ok()?);
            }
            st.keys.insert(k.clone(), keys);
            st.groups.insert(k, g);
        }
        if !r.0.is_empty() {
            return None;
        }
        Some(Member { identity, sig_sk, sig_pk, store: Shared(Arc::new(Mutex::new(st))), err: String::new() })
    }
}

fn kind_name(m: &ReceivedMessage) -> &'static str {
    match m {
        ReceivedMessage::GroupInfo(_) => "group_info",
        ReceivedMessage::Welcome => "welcome",
        ReceivedMessage::KeyPackage(_) => "key_package",
        _ => "unknown",
    }
}

fn identity_of(s: &SigningIdentity) -> String {
    s.credential.as_basic().map(|c| String::from_utf8_lossy(&c.identifier).into_owned()).unwrap_or_default()
}

fn payload_key<C: MlsConfig>(g: &Group<C>) -> R<[u8; 32]> {
    let s = g.export_secret(b"cordn", b"group-payload", 32).map_err(e("exporter"))?;
    s.as_bytes().try_into().map_err(|_| "exporter size".to_string())
}

fn seal(k: &[u8; 32], pt: &[u8]) -> Vec<u8> {
    let mut n = [0u8; 12];
    getrandom::fill(&mut n).expect("random");
    let c = ChaCha20Poly1305::new(k.into());
    let ct = c.encrypt(&n.into(), pt).expect("seal");
    [n.as_slice(), &ct].concat()
}

fn unseal(k: &[u8; 32], b: &[u8]) -> Option<Vec<u8>> {
    if b.len() < 12 + 16 {
        return None;
    }
    let n: [u8; 12] = b[..12].try_into().ok()?;
    ChaCha20Poly1305::new(k.into()).decrypt(&n.into(), &b[12..]).ok()
}

// 0xC04D: u16 version, then name, description, admins (32-byte keys), icon,
// image URL, each with a u16 length.
fn meta<C: MlsConfig>(g: &Group<C>) -> Option<(String, String, Vec<String>)> {
    let ext = g.context().extensions.iter().find(|x| x.extension_type == ExtensionType::new(META))?;
    parse_meta(&ext.extension_data)
}

pub fn parse_meta(d: &[u8]) -> Option<(String, String, Vec<String>)> {
    let mut r = Rd(d);
    let _version = r.u16()?;
    let mut f = || -> Option<&[u8]> {
        let n = r.u16()? as usize;
        r.take(n)
    };
    let name = std::str::from_utf8(f()?).ok()?.to_string();
    let desc = std::str::from_utf8(f()?).ok()?.to_string();
    let a = f()?;
    if a.len() % 32 != 0 {
        return None;
    }
    let admins = a.chunks(32).map(|c| c.iter().map(|b| format!("{b:02x}")).collect()).collect();
    Some((name, desc, admins))
}

struct Rd<'a>(&'a [u8]);
impl<'a> Rd<'a> {
    fn take(&mut self, n: usize) -> Option<&'a [u8]> {
        if self.0.len() < n {
            return None;
        }
        let (a, b) = self.0.split_at(n);
        self.0 = b;
        Some(a)
    }
    fn u16(&mut self) -> Option<u16> {
        Some(u16::from_be_bytes(self.take(2)?.try_into().ok()?))
    }
    fn u32(&mut self) -> Option<u32> {
        Some(u32::from_be_bytes(self.take(4)?.try_into().ok()?))
    }
    fn u64(&mut self) -> Option<u64> {
        Some(u64::from_be_bytes(self.take(8)?.try_into().ok()?))
    }
    fn var(&mut self) -> Option<&'a [u8]> {
        let n = self.u32()? as usize;
        self.take(n)
    }
}
fn put_u32(o: &mut Vec<u8>, n: u32) {
    o.extend_from_slice(&n.to_be_bytes());
}
fn put(o: &mut Vec<u8>, b: &[u8]) {
    put_u32(o, b.len() as u32);
    o.extend_from_slice(b);
}

fn push_str(o: &mut String, s: &str) {
    o.push('"');
    for c in s.chars() {
        match c {
            '"' => o.push_str("\\\""),
            '\\' => o.push_str("\\\\"),
            c if (c as u32) < 0x20 => o.push_str(&format!("\\u{:04x}", c as u32)),
            c => o.push(c),
        }
    }
    o.push('"');
}

// ------------------------------------------------------------------ C API

#[repr(C)]
pub struct T5Buf {
    pub p: *mut u8,
    pub n: usize,
}

fn give(v: Vec<u8>, out: *mut T5Buf) {
    if out.is_null() {
        return;
    }
    let mut b = v.into_boxed_slice();
    let n = b.len();
    let p = b.as_mut_ptr();
    std::mem::forget(b);
    unsafe { *out = T5Buf { p, n } };
}

unsafe fn sl<'a>(p: *const u8, n: usize) -> &'a [u8] {
    if p.is_null() || n == 0 {
        &[]
    } else {
        std::slice::from_raw_parts(p, n)
    }
}

fn run<T>(m: *mut Member, f: impl FnOnce(&Member) -> R<T>, ok: impl FnOnce(T)) -> i32 {
    let Some(m) = (unsafe { m.as_mut() }) else { return -1 };
    match f(m) {
        Ok(v) => {
            m.err.clear();
            ok(v);
            0
        }
        Err(x) => {
            m.err = x;
            -1
        }
    }
}

/// New member with a fresh signing key. `identity` is the Nostr pubkey hex.
#[no_mangle]
pub unsafe extern "C" fn t5mls_new(identity: *const u8, n: usize) -> *mut Member {
    match Member::new(sl(identity, n)) {
        Ok(m) => Box::into_raw(Box::new(m)),
        Err(_) => std::ptr::null_mut(),
    }
}

/// Member from a blob made by t5mls_save, or null if it is not one.
#[no_mangle]
pub unsafe extern "C" fn t5mls_load(blob: *const u8, n: usize) -> *mut Member {
    match Member::load(sl(blob, n)) {
        Some(m) => Box::into_raw(Box::new(m)),
        None => std::ptr::null_mut(),
    }
}

#[no_mangle]
pub unsafe extern "C" fn t5mls_free(m: *mut Member) {
    if !m.is_null() {
        drop(Box::from_raw(m));
    }
}

#[no_mangle]
pub unsafe extern "C" fn t5mls_buf_free(b: *mut T5Buf) {
    if let Some(b) = b.as_mut() {
        if !b.p.is_null() {
            let mut v = Box::from_raw(std::ptr::slice_from_raw_parts_mut(b.p, b.n));
            v.zeroize();
        }
        b.p = std::ptr::null_mut();
        b.n = 0;
    }
}

/// Last error message (NUL-terminated, valid until the next call).
#[no_mangle]
pub unsafe extern "C" fn t5mls_error(m: *mut Member, out: *mut c_char, cap: usize) {
    if out.is_null() || cap == 0 {
        return;
    }
    let s = m.as_ref().map(|m| m.err.as_bytes()).unwrap_or(b"no member");
    let n = s.len().min(cap - 1);
    std::ptr::copy_nonoverlapping(s.as_ptr(), out as *mut u8, n);
    *out.add(n) = 0;
}

#[no_mangle]
pub unsafe extern "C" fn t5mls_save(m: *mut Member, out: *mut T5Buf) -> i32 {
    run(m, |m| Ok(m.save().to_vec()), |v| give(v, out))
}

/// Raw KeyPackage (as Cordn publishes it) and its MLS KeyPackageRef.
#[no_mangle]
pub unsafe extern "C" fn t5mls_key_package(m: *mut Member, now: u64, kp: *mut T5Buf, kp_ref: *mut T5Buf) -> i32 {
    run(m, |m| m.key_package(now), |(a, b)| {
        give(a, kp);
        give(b, kp_ref)
    })
}

/// Joins from a Welcome (MLSMessage bytes); `gid` gets the room id.
#[no_mangle]
pub unsafe extern "C" fn t5mls_join(m: *mut Member, w: *const u8, n: usize, now: u64, gid: *mut T5Buf) -> i32 {
    run(m, |m| m.join(sl(w, n), now), |v| give(v, gid))
}

/// JSON array of room ids.
#[no_mangle]
pub unsafe extern "C" fn t5mls_groups(m: *mut Member, out: *mut T5Buf) -> i32 {
    run(m, |m| Ok(m.groups()), |v| give(v.into_bytes(), out))
}

/// JSON: epoch, members (pubkeys), me (index), name, description, admins.
#[no_mangle]
pub unsafe extern "C" fn t5mls_info(m: *mut Member, gid: *const u8, gn: usize, out: *mut T5Buf) -> i32 {
    run(m, |m| m.info(sl(gid, gn)), |v| give(v.into_bytes(), out))
}

/// Opens and processes one sealed room message. `json` gets
/// {"type":"app","sender","aad","epoch"} (data = the application bytes),
/// {"type":"commit","epoch","committer","removed"}, or {"type":"proposal"}.
#[no_mangle]
pub unsafe extern "C" fn t5mls_process(m: *mut Member, gid: *const u8, gn: usize, msg: *const u8, n: usize, now: u64,
                                       json: *mut T5Buf, data: *mut T5Buf) -> i32 {
    run(m, |m| m.process(sl(gid, gn), sl(msg, n), now), |(j, d)| {
        give(j.into_bytes(), json);
        give(d, data)
    })
}

/// Encrypts and seals an application message (Cordn: the envelope JSON,
/// with the sender pubkey as authenticated data).
#[no_mangle]
pub unsafe extern "C" fn t5mls_send(m: *mut Member, gid: *const u8, gn: usize, d: *const u8, n: usize,
                                    aad: *const u8, an: usize, out: *mut T5Buf) -> i32 {
    run(m, |m| m.send(sl(gid, gn), sl(d, n), sl(aad, an)), |v| give(v, out))
}

/// Sealed self-update commit, already applied locally.
#[no_mangle]
pub unsafe extern "C" fn t5mls_update(m: *mut Member, gid: *const u8, gn: usize, out: *mut T5Buf) -> i32 {
    run(m, |m| m.update(sl(gid, gn)), |v| give(v, out))
}

/// Drops a room's state (left or removed).
#[no_mangle]
pub unsafe extern "C" fn t5mls_forget(m: *mut Member, gid: *const u8, gn: usize) -> i32 {
    run(m, |m| {
        m.forget(sl(gid, gn));
        Ok(())
    }, |_| ())
}
