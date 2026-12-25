//! One exclusive A640 command slot on an already-open Sweet connection.
//! This is a copy-only client, not an implementation of the A7xx renderer.
use backend_xnu_adreno::{abi::*, transport::XnuAdrenoTransport, XnuAdrenoError};
use native_metal_schema::NmResourceDescriptor;
use std::sync::atomic::{fence, Ordering};

#[repr(C)]
pub struct Mapping {
    pub map: NativeAdrenoAbiBoMap,
    pub bytes: u64,
    pub generation: u64,
}
#[repr(C)]
pub struct Texture {
    pub backing: Mapping,
    pub descriptor: NmResourceDescriptor,
}
#[repr(C)]
struct Context {
    params: NativeAdrenoAbiParams,
    device: NativeAdrenoAbiDeviceInfo,
    generation: u64,
}
const _: () = {
    assert!(size_of::<Mapping>() == 48 && size_of::<Texture>() == 128 && size_of::<Context>() == 96);
};
unsafe extern "C" {
    fn nm_a640_encode(ctx: &Context, batch: *const u8, len: usize, src: &Texture, dst: &Texture,
                      ib: &Mapping, offset: u64, cpu: *mut u8, capacity: usize,
                      out: &mut NativeAdrenoAbiSubmit) -> i32;
}

#[derive(Debug)]
pub enum CopyError {
    Transport(XnuAdrenoError),
    Encode(i32),
    Pending(u64),
    UnknownSubmission,
}
impl From<XnuAdrenoError> for CopyError {
    fn from(error: XnuAdrenoError) -> Self { Self::Transport(error) }
}

fn request<T: XnuAdrenoTransport>(io: &mut T, method: u32, input: &[u8], output: &mut [u8])
    -> Result<(), CopyError> {
    if io.call_tunnel(method, input, output)? != output.len() {
        return Err(XnuAdrenoError::AbiMismatch("unexpected A640 reply size").into());
    }
    Ok(())
}

enum Slot { Free, Pending(u64), Unknown }

#[must_use = "retire the copy before reusing or unmapping the command BO"]
pub struct CopyQueue<'a, T> {
    io: &'a mut T,
    ctx: Context,
    ib: &'a Mapping,
    cpu: &'a mut [u8],
    offset: u64,
    slot: Slot,
}

impl<'a, T: XnuAdrenoTransport> CopyQueue<'a, T> {
    /// The caller supplies the exclusively leased WC view of the IB BO and
    /// keeps the native mappings live until wait succeeds or the client closes.
    /// Dropping this wrapper does not retire work. After an unknown submission,
    /// close the client; never reopen the wrapper over the same command storage.
    pub fn open(io: &'a mut T, generation: u64, ib: &'a Mapping, cpu: &'a mut [u8], offset: u64)
        -> Result<Self, CopyError> {
        if !io.supports_submit() {
            return Err(XnuAdrenoError::UnsupportedMethod(method::SUBMIT).into());
        }
        let mut ctx = Context { params: Default::default(), device: Default::default(), generation };
        request(io, method::QUERY, &[], as_bytes_mut(&mut ctx.params))?;
        request(io, method::GET_DEVICE_INFO, &[], as_bytes_mut(&mut ctx.device))?;
        if ctx.device.chip_id != 0x0604_0001 {
            return Err(XnuAdrenoError::UnsupportedChip(ctx.device.chip_id).into());
        }
        Ok(Self { io, ctx, ib, cpu, offset, slot: Slot::Free })
    }

    pub fn submit(&mut self, batch: &[u8], src: &'a Texture, dst: &'a Texture) -> Result<u64, CopyError> {
        match self.slot {
            Slot::Pending(f) => return Err(CopyError::Pending(f)),
            Slot::Unknown => return Err(CopyError::UnknownSubmission),
            Slot::Free => (),
        }
        let mut submit = NativeAdrenoAbiSubmit::default();
        // SAFETY: input slices and output are disjoint, live for this call, and
        // the C++ emitter validates both lengths before writing any IB bytes.
        let status = unsafe { nm_a640_encode(&self.ctx, batch.as_ptr(), batch.len(), src, dst,
            self.ib, self.offset, self.cpu.as_mut_ptr(), self.cpu.len(), &mut submit) };
        if status != 0 { return Err(CopyError::Encode(status)); }
        // Sweet's owned BOs are write-combined, never host imports. Publish
        // CPU stores before the syscall; ring_flush also orders the doorbell.
        fence(Ordering::Release);
        #[cfg(target_arch = "aarch64")]
        unsafe { core::arch::asm!("dsb sy", options(nostack, preserves_flags)); }
        let mut result = NativeAdrenoAbiSubmitReply::default();
        // A lost or malformed reply does not prove the CP never saw this IB.
        self.slot = Slot::Unknown;
        request(self.io, method::SUBMIT, as_bytes(&submit), as_bytes_mut(&mut result))?;
        if result.fence as u32 == 0 { return Err(CopyError::UnknownSubmission); }
        self.slot = Slot::Pending(result.fence);
        Ok(result.fence)
    }

    pub fn wait(&mut self, timeout_ns: u64) -> Result<(), CopyError> {
        let ticket = match self.slot {
            Slot::Free => return Ok(()),
            Slot::Unknown => return Err(CopyError::UnknownSubmission),
            Slot::Pending(ticket) => ticket,
        };
        let wait = NativeAdrenoAbiWaitFence { fence: ticket, timeout_ns };
        request(self.io, method::WAIT_FENCE, as_bytes(&wait), &mut [])?;
        fence(Ordering::Acquire);
        self.slot = Slot::Free;
        Ok(())
    }
}
