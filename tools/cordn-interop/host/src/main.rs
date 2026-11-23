// Interop driver: an mls-rs Cordn member controlled over stdin/stdout JSON lines.
use base64::{engine::general_purpose::STANDARD as B64, Engine};
use chacha20poly1305::{aead::{Aead, KeyInit}, ChaCha20Poly1305, Nonce};
use mls_rs::{
    client_builder::MlsConfig,
    group::ReceivedMessage,
    identity::{basic::{BasicCredential, BasicIdentityProvider}, SigningIdentity},
    CipherSuite, CipherSuiteProvider, Client, CryptoProvider, ExtensionList, Group, MlsMessage,
    mls_rs_codec::MlsEncode,
};
use mls_rs::extension::ExtensionType;
use mls_rs_crypto_rustcrypto::RustCryptoProvider;
use rand_core::RngCore;
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::io::{BufRead, Write};

const CS: CipherSuite = CipherSuite::CURVE25519_AES128;
const META: u16 = 0xC04D;

fn client(pubkey: &str) -> Client<impl MlsConfig> {
    let cp = RustCryptoProvider::default();
    let cs = cp.cipher_suite_provider(CS).unwrap();
    let (sk, pk) = cs.signature_key_generate().unwrap();
    let cred = BasicCredential::new(pubkey.as_bytes().to_vec());
    Client::builder()
        .identity_provider(BasicIdentityProvider)
        .crypto_provider(cp)
        .extension_type(ExtensionType::new(META))
        .signing_identity(SigningIdentity::new(cred.into_credential(), pk), sk, CS)
        .build()
}

fn key<C: MlsConfig>(g: &Group<C>) -> [u8; 32] {
    let s = g.export_secret(b"cordn", b"group-payload", 32).unwrap();
    s.as_bytes().try_into().unwrap()
}
fn seal(k: &[u8; 32], pt: &[u8]) -> String {
    let mut n = [0u8; 12];
    rand_core::OsRng.fill_bytes(&mut n);
    let ct = ChaCha20Poly1305::new(k.into()).encrypt(Nonce::from_slice(&n), pt).unwrap();
    B64.encode([n.as_slice(), &ct].concat())
}
fn unseal(k: &[u8; 32], b: &str) -> Vec<u8> {
    let p = B64.decode(b).unwrap();
    ChaCha20Poly1305::new(k.into()).decrypt(Nonce::from_slice(&p[..12]), &p[12..]).expect("unseal")
}
fn members<C: MlsConfig>(g: &Group<C>) -> Vec<String> {
    g.roster().members().iter().map(|m| {
        let c = m.signing_identity.credential.as_basic().unwrap();
        String::from_utf8(c.identifier.clone()).unwrap()
    }).collect()
}
fn meta_name<C: MlsConfig>(g: &Group<C>) -> Value {
    let ext = g.context().extensions.iter().find(|e| e.extension_type == ExtensionType::new(META));
    match ext {
        None => Value::Null,
        Some(e) => {
            let d = &e.extension_data;
            let n = u16::from_be_bytes([d[2], d[3]]) as usize;
            json!(String::from_utf8_lossy(&d[4..4 + n]))
        }
    }
}
fn event_id(pubkey: &str, at: u64, kind: u64, content: &str) -> String {
    let ser = serde_json::to_string(&json!([0, pubkey, at, kind, [], content])).unwrap();
    hex::encode(Sha256::digest(ser.as_bytes()))
}

fn main() {
    let mut pubkey = String::new();
    let mut cl = None;
    let mut grp = None;
    let stdin = std::io::stdin();
    for line in stdin.lock().lines() {
        let r: Value = serde_json::from_str(&line.unwrap()).unwrap();
        let out = match r["cmd"].as_str().unwrap() {
            "init" => { pubkey = r["pubkey"].as_str().unwrap().into(); cl = Some(client(&pubkey)); json!({}) }
            "kp" => {
                let m = cl.as_ref().unwrap().generate_key_package_message(ExtensionList::default(), ExtensionList::default(), None).unwrap();
                let b = m.mls_encode_to_vec().unwrap();
                let cs = RustCryptoProvider::default().cipher_suite_provider(CS).unwrap();
                let r = m.into_key_package().unwrap().to_reference(&cs).unwrap();
                // strip MLSMessage header: raw KeyPackage like Cordn; ref = MLS KeyPackageRef (hex)
                json!({"kp": B64.encode(&b[4..]), "ref": hex::encode(r.as_ref())})
            }
            "join" => {
                let w = MlsMessage::from_bytes(&B64.decode(r["welcome"].as_str().unwrap()).unwrap()).unwrap();
                let (g, _) = cl.as_ref().unwrap().join_group(None, &w, None).unwrap();
                let o = json!({"gid": String::from_utf8_lossy(g.group_id()), "epoch": g.current_epoch(), "members": members(&g), "name": meta_name(&g), "exporter": hex::encode(key(&g))});
                grp = Some(g); o
            }
            "process" => {
                let g = grp.as_mut().unwrap();
                let raw = unseal(&key(g), r["payload"].as_str().unwrap());
                let m = MlsMessage::from_bytes(&raw).unwrap();
                match g.process_incoming_message(m).unwrap() {
                    ReceivedMessage::ApplicationMessage(a) => {
                        let ev: Value = serde_json::from_slice(a.data()).unwrap();
                        let ok = ev["id"] == json!(event_id(ev["pubkey"].as_str().unwrap(), ev["created_at"].as_u64().unwrap(), ev["kind"].as_u64().unwrap(), ev["content"].as_str().unwrap()));
                        json!({"type":"app","event": ev, "id_ok": ok, "aad": String::from_utf8_lossy(&a.authenticated_data)})
                    }
                    ReceivedMessage::Commit(_) => json!({"type":"commit","epoch": g.current_epoch(), "members": members(g), "exporter": hex::encode(key(g))}),
                    other => json!({"type": format!("{other:?}")}),
                }
            }
            "send" => {
                let g = grp.as_mut().unwrap();
                let at = 1_790_000_000u64; let content = r["content"].as_str().unwrap();
                let ev = json!({"pubkey": pubkey, "created_at": at, "kind": 9, "tags": [], "content": content, "id": event_id(&pubkey, at, 9, content)});
                let m = g.encrypt_application_message(serde_json::to_string(&ev).unwrap().as_bytes(), pubkey.as_bytes().to_vec()).unwrap();
                json!({"payload": seal(&key(g), &m.mls_encode_to_vec().unwrap())})
            }
            "add" => {
                let g = grp.as_mut().unwrap();
                let mut kp = vec![0, 1, 0, 5];
                kp.extend(B64.decode(r["kp"].as_str().unwrap()).unwrap());
                let k = key(g); // commits are sealed under the from-epoch
                let c = g.commit_builder().add_member(MlsMessage::from_bytes(&kp).unwrap()).unwrap().build().unwrap();
                g.apply_pending_commit().unwrap();
                json!({"commit": seal(&k, &c.commit_message.mls_encode_to_vec().unwrap()),
                       "welcome": B64.encode(c.welcome_messages[0].mls_encode_to_vec().unwrap()),
                       "epoch": g.current_epoch(), "exporter": hex::encode(key(g))})
            }
            "update" => {
                let g = grp.as_mut().unwrap();
                let k = key(g);
                let c = g.commit_builder().build().unwrap();
                g.apply_pending_commit().unwrap();
                json!({"commit": seal(&k, &c.commit_message.mls_encode_to_vec().unwrap()), "epoch": g.current_epoch(), "exporter": hex::encode(key(g))})
            }
            c => panic!("unknown {c}"),
        };
        println!("{out}");
        std::io::stdout().flush().unwrap();
    }
}
