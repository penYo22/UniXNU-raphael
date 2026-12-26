//! Dedicated SweetAdreno630 type-0 connection. The AGX open type and mailbox
//! in upstream IoKitAdrenoTransport do not belong to this service.
use backend_xnu_adreno::{XnuAdrenoError as Error, abi::*,
                         transport::{NATIVE_ADRENO_PROBE_METHOD, XnuAdrenoTransport}};
use std::{ffi::{c_char, c_void}, ptr::null_mut};

// Apple IOKitLib.h; mach_task_self() is a macro for a libSystem data symbol.
// On Linux the offline replay provides these symbols, including the task port.
#[cfg_attr(target_vendor = "apple", link(name = "IOKit", kind = "framework"))]
unsafe extern "C" {
    static mach_task_self_: u32;
    fn IOServiceMatching(name: *const c_char) -> *mut c_void;
    fn IOServiceGetMatchingService(main: u32, dict: *mut c_void) -> u32;
    fn IOObjectRelease(service: u32) -> i32;
    fn IOServiceOpen(service: u32, task: u32, kind: u32, port: &mut u32) -> i32;
    fn IOServiceClose(port: u32) -> i32;
    fn IOConnectCallStructMethod(port: u32, selector: u32, input: *const u8, size: usize,
                                 output: *mut u8, capacity: *mut usize) -> i32;
    fn IOConnectMapMemory64(port: u32, token: u32, task: u32, address: &mut u64,
                            size: &mut u64, options: u32) -> i32;
    fn IOConnectUnmapMemory64(port: u32, token: u32, task: u32, address: u64) -> i32;
}

fn check(method: u32, status: i32) -> Result<(), Error> {
    match status {
        0 => Ok(()),
        // kIOReturnNoSpace from Sweet's exact-IOVA reservation only.
        s if method == method::BO_MAP && s as u32 == 0xe000_02db => Err(Error::VaSpaceExhausted),
        _ => Err(Error::IoKitError { method, status }),
    }
}

pub(super) struct Sweet(u32);

impl Sweet {
    pub fn open() -> Result<Self, Error> {
        let mut port = 0;
        // SAFETY: matching consumes the dictionary; the service right is
        // released even on open failure. The connection is owned by Drop.
        unsafe {
            let dict = IOServiceMatching(c"SweetAdreno630".as_ptr());
            if dict.is_null() { return Err(Error::AbiMismatch("no matching dictionary")); }
            let service = IOServiceGetMatchingService(0, dict);
            if service == 0 { return Err(Error::AbiMismatch("SweetAdreno630 unavailable")); }
            let status = IOServiceOpen(service, mach_task_self_, 0, &mut port);
            IOObjectRelease(service);
            check(0, status)?;
        }
        if port == 0 { return Err(Error::AbiMismatch("empty Sweet connection")); }
        let mut io = Self(port);
        io.call_tunnel(NATIVE_ADRENO_PROBE_METHOD, &[], &mut [])?;
        Ok(io)
    }
}

impl Drop for Sweet {
    fn drop(&mut self) { unsafe { IOServiceClose(self.0); } }
}

impl XnuAdrenoTransport for Sweet {
    fn call_tunnel(&mut self, op: u32, input: &[u8], out: &mut [u8]) -> Result<usize, Error> {
        let mut wire = [0u8; 4096];
        if input.len() > wire.len() - 8 { return Err(Error::InvalidArgument("oversized NTNL")); }
        let n = 8 + input.len();
        wire[..4].copy_from_slice(&NATIVE_ADRENO_TUNNEL_MAGIC.to_le_bytes());
        wire[4..8].copy_from_slice(&op.to_le_bytes());
        wire[8..n].copy_from_slice(input);
        let mut len = out.len();
        let (data, size) = if out.is_empty() { (null_mut(), null_mut()) }
            else { (out.as_mut_ptr(), &raw mut len) };
        // Selector zero is Sweet's NTNL entry. Do not search other services or
        // selectors if this connection cannot issue the call.
        check(op, unsafe { IOConnectCallStructMethod(self.0, 0, wire.as_ptr(), n, data, size) })?;
        Ok(len)
    }

    fn map_cpu_view(&mut self, token: u32) -> Result<(*mut u8, usize), Error> {
        let (mut va, mut size) = (0, 0);
        check(method::BO_CPU_MAP, unsafe {
            IOConnectMapMemory64(self.0, token, mach_task_self_, &mut va, &mut size, 1) // kIOMapAnywhere
        })?;
        Ok((va as *mut u8, size as usize))
    }

    fn unmap_cpu_view(&mut self, token: u32, ptr: *mut u8) -> Result<(), Error> {
        check(method::BO_CPU_UNMAP, unsafe {
            IOConnectUnmapMemory64(self.0, token, mach_task_self_, ptr as u64)
        })
    }
}
