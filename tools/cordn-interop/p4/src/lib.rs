//! Size probe: the mls-rs calls a Tab5 Cordn member needs, behind a C ABI.
#![no_std]
extern crate alloc;
use alloc::{boxed::Box, vec::Vec};
use core::alloc::{GlobalAlloc, Layout};
use mls_rs::{
    client_builder::MlsConfig, extension::ExtensionType,
    identity::{basic::{BasicCredential, BasicIdentityProvider}, SigningIdentity},
    mls_rs_codec::MlsEncode, CipherSuite, CipherSuiteProvider, Client, CryptoProvider, ExtensionList, Group, MlsMessage,
};
use mls_rs_crypto_rustcrypto::RustCryptoProvider;

extern "C" {
    fn malloc(n: usize) -> *mut u8;
    fn free(p: *mut u8);
    fn esp_fill_random(buf: *mut u8, len: usize);
    fn abort() -> !;
}
struct Heap;
unsafe impl GlobalAlloc for Heap {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 { if l.align() <= 16 { malloc(l.size()) } else { core::ptr::null_mut() } }
    unsafe fn dealloc(&self, p: *mut u8, _: Layout) { free(p) }
}
#[global_allocator] static A: Heap = Heap;
#[panic_handler] fn panic(_: &core::panic::PanicInfo) -> ! { unsafe { abort() } }
#[no_mangle] unsafe extern "Rust" fn __getrandom_v03_custom(d: *mut u8, n: usize) -> Result<(), getrandom::Error> { esp_fill_random(d, n); Ok(()) }

const CS: CipherSuite = CipherSuite::CURVE25519_AES128;
fn mk(id: &[u8]) -> Client<impl MlsConfig> {
    let cp = RustCryptoProvider::default();
    let (sk, pk) = cp.cipher_suite_provider(CS).unwrap().signature_key_generate().unwrap();
    Client::builder().identity_provider(BasicIdentityProvider).crypto_provider(cp)
        .extension_type(ExtensionType::new(0xC04D))
        .signing_identity(SigningIdentity::new(BasicCredential::new(id.to_vec()).into_credential(), pk), sk, CS).build()
}

unsafe fn sl<'a>(p: *const u8, n: usize) -> &'a [u8] { core::slice::from_raw_parts(p, n) }
fn out(v: Vec<u8>, o: *mut u8, cap: usize) -> isize { if v.len() > cap { return -1 } unsafe { core::ptr::copy_nonoverlapping(v.as_ptr(), o, v.len()) }; v.len() as isize }


#[no_mangle] pub unsafe extern "C" fn cmls_probe(id: *const u8, idn: usize, inp: *const u8, inn: usize, mode: u32, o: *mut u8, cap: usize) -> isize {
    let c = mk(sl(id, idn));
    match mode {
        0 => out(c.generate_key_package_message(ExtensionList::default(), ExtensionList::default(), None).unwrap().mls_encode_to_vec().unwrap(), o, cap),
        _ => {
            let w = MlsMessage::from_bytes(sl(inp, inn)).unwrap();
            let (mut g, _) = c.join_group(None, &w, None).unwrap();
            let _ = g.process_incoming_message(MlsMessage::from_bytes(sl(inp, inn)).unwrap());
            let k = g.export_secret(b"cordn", b"group-payload", 32).unwrap();
            let m = g.encrypt_application_message(k.as_bytes(), Vec::new()).unwrap();
            let cm = g.commit_builder().add_member(MlsMessage::from_bytes(sl(inp, inn)).unwrap()).unwrap().remove_member(1).unwrap().build().unwrap();
            g.apply_pending_commit().unwrap();
            let _ = g.roster().members();
            let mut v = m.mls_encode_to_vec().unwrap(); v.extend(cm.commit_message.mls_encode_to_vec().unwrap());
            out(v, o, cap)
        }
    }
}
