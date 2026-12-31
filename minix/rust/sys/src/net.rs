//! The network interfaces: what `ifconfig` shows of them.

use std::net::Ipv4Addr;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Carrier {
    /// The driver does not say.
    #[default]
    Unknown,
    No,
    Yes,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Interface {
    pub name: String,
    pub up: bool,
    pub loopback: bool,
    pub carrier: Carrier,
    /// With the number of bits that the network has.
    pub addresses: Vec<(Ipv4Addr, u32)>,
    /// Bytes.
    pub received: u64,
    pub sent: u64,
}

/// In the order of the system.  None if there is no network stack.
#[cfg(target_os = "netbsd")]
pub fn interfaces() -> Option<Vec<Interface>> {
    use std::ffi::{c_char, c_int, c_uint, c_void, CStr};

    /// `struct ifaddrs`.
    #[repr(C)]
    struct IfAddrs {
        next: *const IfAddrs,
        name: *const c_char,
        flags: c_uint,
        addr: *const u8,
        netmask: *const u8,
        dstaddr: *const u8,
        data: *const c_void,
    }

    /// The beginning of `struct if_data`.
    #[repr(C)]
    #[derive(Clone, Copy)]
    struct IfData {
        kind: [u8; 3],
        link_state: c_int,
        mtu: u64,
        metric: u64,
        baudrate: u64,
        ipackets: u64,
        ierrors: u64,
        opackets: u64,
        oerrors: u64,
        collisions: u64,
        ibytes: u64,
        obytes: u64,
    }

    extern "C" {
        fn getifaddrs(list: *mut *const IfAddrs) -> c_int;
        fn freeifaddrs(list: *const IfAddrs);
    }

    const UP: c_uint = 1;
    const LOOPBACK: c_uint = 8;
    const AF_INET: u8 = 2;
    const AF_LINK: u8 = 18;

    /// The address in a `sockaddr_in`; a mask may be cut after its last one.
    ///
    /// # Safety
    /// `sa` points to a sockaddr as long as its first byte says.
    unsafe fn address(sa: *const u8) -> [u8; 4] {
        let len = unsafe { *sa } as usize;
        std::array::from_fn(|i| if 4 + i < len { unsafe { *sa.add(4 + i) } } else { 0 })
    }

    let mut list = std::ptr::null();
    // SAFETY: the list is written on success only.
    if unsafe { getifaddrs(&mut list) } != 0 {
        return None;
    }
    let mut all: Vec<Interface> = Vec::new();
    let mut at = list;
    while !at.is_null() {
        // SAFETY: an entry of the list, which lives until freeifaddrs; its
        // pointers are null or to what their names say.
        unsafe {
            let e = &*at;
            at = e.next;
            let name = CStr::from_ptr(e.name).to_string_lossy();
            let i = all.iter().position(|i| i.name == name).unwrap_or_else(|| {
                all.push(Interface { name: name.into_owned(), ..Interface::default() });
                all.len() - 1
            });
            let i = &mut all[i];
            i.up = e.flags & UP != 0;
            i.loopback = e.flags & LOOPBACK != 0;
            if e.addr.is_null() {
                continue;
            }
            match *e.addr.add(1) {
                AF_LINK if !e.data.is_null() => {
                    let d = e.data.cast::<IfData>().read_unaligned();
                    i.carrier = match d.link_state {
                        1 => Carrier::No,
                        2 => Carrier::Yes,
                        _ => Carrier::Unknown,
                    };
                    (i.received, i.sent) = (d.ibytes, d.obytes);
                }
                AF_INET => {
                    let mask = if e.netmask.is_null() { [255; 4] } else { address(e.netmask) };
                    let bits = u32::from_be_bytes(mask).leading_ones();
                    i.addresses.push((address(e.addr).into(), bits));
                }
                _ => {}
            }
        }
    }
    // SAFETY: what getifaddrs has given, once.
    unsafe { freeifaddrs(list) };
    Some(all)
}

/// The host that the tests run on is of no interest.
#[cfg(not(target_os = "netbsd"))]
pub fn interfaces() -> Option<Vec<Interface>> {
    None
}
