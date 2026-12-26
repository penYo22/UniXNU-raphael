//! One exclusive A640 command slot. The owning session controls all three BOs.
//! Copies and both clear paths share one fence and the same recovery rules.
use backend_xnu_adreno::{abi::*, transport::XnuAdrenoTransport, XnuAdrenoError};
use native_metal_schema::NmResourceDescriptor;
use std::sync::atomic::{fence, Ordering};

#[repr(C)]
#[derive(Clone, Copy)]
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
    fn nm_a640_supported(ctx: &Context) -> bool;
    fn nm_a640_encode(ctx: &Context, batch: *const u8, len: usize, src: Option<&Texture>, dst: &Texture,
                      ib: &Mapping, offset: u64, cpu: *mut u8, capacity: usize,
                      out: &mut NativeAdrenoAbiSubmit) -> i32;
}

#[derive(Debug)]
pub enum CopyError {
    Transport(XnuAdrenoError),
    Encode(i32),
    Pending(u64),
    UnknownSubmission,
    InvalidLayout,
    NoSubmission,
    Planner,
}
impl From<XnuAdrenoError> for CopyError {
    fn from(error: XnuAdrenoError) -> Self { Self::Transport(error) }
}

pub(super) fn request<T: XnuAdrenoTransport>(io: &mut T, method: u32, input: &[u8], output: &mut [u8])
    -> Result<(), CopyError> {
    if io.call_tunnel(method, input, output)? != output.len() {
        return Err(XnuAdrenoError::AbiMismatch("unexpected A640 reply size").into());
    }
    Ok(())
}

enum Slot { Free(u64), Pending(u64), Unknown }

#[must_use = "retire the blit before reusing or unmapping the command BO"]
pub(crate) struct CopyQueue<T> {
    pub(super) io: T,
    ctx: Context,
    slot: Slot,
}

impl<T: XnuAdrenoTransport> CopyQueue<T> {
    pub fn open(mut io: T, generation: u64) -> Result<Self, CopyError> {
        if !io.supports_submit() {
            return Err(XnuAdrenoError::UnsupportedMethod(method::SUBMIT).into());
        }
        let mut ctx = Context { params: Default::default(), device: Default::default(), generation };
        request(&mut io, method::QUERY, &[], as_bytes_mut(&mut ctx.params))?;
        request(&mut io, method::GET_DEVICE_INFO, &[], as_bytes_mut(&mut ctx.device))?;
        if ctx.device.chip_id != 0x0604_0001 {
            return Err(XnuAdrenoError::UnsupportedChip(ctx.device.chip_id).into());
        }
        // SAFETY: immutable repr(C) record, shared with the encoder. Reject a
        // mismatched aperture or cache contract *before* allocating any BOs.
        if !unsafe { nm_a640_supported(&ctx) } {
            return Err(XnuAdrenoError::AbiMismatch("unsupported Sweet configuration").into());
        }
        Ok(Self { io, ctx, slot: Slot::Free(0) })
    }

    pub(super) fn params(&self) -> &NativeAdrenoAbiParams { &self.ctx.params }
    pub(super) fn device(&self) -> &NativeAdrenoAbiDeviceInfo { &self.ctx.device }

    pub(super) fn idle(&self) -> Result<u64, CopyError> {
        match self.slot {
            Slot::Pending(f) => Err(CopyError::Pending(f)),
            Slot::Unknown => Err(CopyError::UnknownSubmission),
            Slot::Free(last) => Ok(last),
        }
    }

    pub fn submit(&mut self, batch: &[u8], src: Option<&Texture>, dst: &Texture,
                  ib: &Mapping, offset: u64, cpu: &mut [u8]) -> Result<u64, CopyError> {
        let last = self.idle()?;
        let mut submit = NativeAdrenoAbiSubmit::default();
        // SAFETY: input slices and output are disjoint, live for this call, and
        // the C++ emitter validates both lengths before writing any IB bytes.
        let status = unsafe { nm_a640_encode(&self.ctx, batch.as_ptr(), batch.len(), src, dst,
            ib, offset, cpu.as_mut_ptr(), cpu.len(), &mut submit) };
        if status != 0 { return Err(CopyError::Encode(status)); }
        // Sweet's owned BOs are write-combined, never host imports. Publish
        // CPU stores before the syscall; ring_flush also orders the doorbell.
        fence(Ordering::Release);
        #[cfg(target_arch = "aarch64")]
        unsafe { core::arch::asm!("dsb sy", options(nostack, preserves_flags)); }
        let mut result = NativeAdrenoAbiSubmitReply::default();
        // A lost or malformed reply does not prove the CP never saw this IB.
        self.slot = Slot::Unknown;
        request(&mut self.io, method::SUBMIT, as_bytes(&submit), as_bytes_mut(&mut result))?;
        // Waiting on a previous, already complete fence would release a live
        // IB. Sweet includes CP wrap in the high word, so compare all 64 bits.
        if result.fence as u32 == 0 || result.fence <= last {
            return Err(CopyError::UnknownSubmission);
        }
        self.slot = Slot::Pending(result.fence);
        Ok(result.fence)
    }

    pub fn wait(&mut self, timeout_ns: u64) -> Result<(), CopyError> {
        let ticket = match self.slot {
            Slot::Free(_) => return Err(CopyError::NoSubmission),
            Slot::Unknown => return Err(CopyError::UnknownSubmission),
            Slot::Pending(ticket) => ticket,
        };
        let wait = NativeAdrenoAbiWaitFence { fence: ticket, timeout_ns };
        request(&mut self.io, method::WAIT_FENCE, as_bytes(&wait), &mut [])?;
        #[cfg(target_arch = "aarch64")]
        unsafe { core::arch::asm!("dsb sy", options(nostack, preserves_flags)); }
        fence(Ordering::Acquire);
        self.slot = Slot::Free(ticket);
        Ok(())
    }
}
