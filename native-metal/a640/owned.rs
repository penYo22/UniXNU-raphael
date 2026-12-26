//! Private, connection-scoped WC allocations. No imported memory or caller VAs.
use super::{CopyError, queue::{CopyQueue, Mapping, Texture, request}, sweet::Sweet};
use backend_xnu_adreno::{abi::*, transport::XnuAdrenoTransport, XnuAdrenoError as Error};

pub(super) const PAGE: u64 = 4096;

enum Lease {
    None,
    Unknown,
    Active { token: u32, view: Option<*mut u8> },
}

struct Bo {
    handle: u64,
    lease: Lease,
    bytes: usize,
}

pub(super) struct Owned {
    pub queue: CopyQueue<Sweet>,
    generation: u64,
    top: u64,
    bos: Vec<Bo>,
}

impl Owned {
    pub fn open(generation: u64) -> Result<Self, CopyError> {
        let queue = CopyQueue::open(Sweet::open()?, generation)?;
        let top = queue.device().va_start + queue.device().va_size;
        Ok(Self { queue, generation, top, bos: Vec::with_capacity(3) })
    }

    // Sweet shares a VA window. Work down from the high end, away from the
    // low-first display allocator. Only retry an explicit reservation conflict.
    fn map(&mut self, handle: u64, bytes: u64, permissions: u32) -> Result<Mapping, CopyError> {
        let base = self.queue.device().va_start;
        let mut va = self.top - bytes;
        let mut reply = NativeAdrenoAbiBoMapReply::default();
        for _ in 0..32 {
            if va < base { break; }
            let map = NativeAdrenoAbiBoMap { handle, iova: va, permissions,
                shareability: map_perm::SHARE_OUTER, ..Default::default() };
            match request(&mut self.queue.io, method::BO_MAP, as_bytes(&map), as_bytes_mut(&mut reply)) {
                Ok(()) if reply.iova == va => {
                    self.top = va;
                    return Ok(Mapping { map, bytes, generation: self.generation });
                }
                Ok(()) => return Err(Error::AbiMismatch("unexpected Sweet IOVA").into()),
                Err(CopyError::Transport(Error::VaSpaceExhausted)) => va -= bytes.max(8 << 20),
                Err(e) => return Err(e),
            }
        }
        Err(Error::VaSpaceExhausted.into())
    }

    // Construction is all-or-close: record ownership at each successful step
    // so errors halfway through creation also unwind the preceding allocations.
    pub fn allocate(&mut self, size: u64, permissions: u32) -> Result<Mapping, CopyError> {
        let bytes = size.checked_next_multiple_of(PAGE).ok_or(CopyError::InvalidLayout)?;
        if bytes == 0 || bytes > self.queue.params().max_bo_bytes { return Err(CopyError::InvalidLayout); }
        let alloc = NativeAdrenoAbiBoAlloc { bytes, align_log2: 12, contiguous: 0 };
        let mut reply = NativeAdrenoAbiBoAllocReply::default();
        request(&mut self.queue.io, method::BO_ALLOC, as_bytes(&alloc), as_bytes_mut(&mut reply))?;
        let handle = reply.handle;
        if handle <= u32::MAX as u64 || self.bos.iter().any(|b| b.handle == handle) {
            return Err(Error::InvalidBoHandle.into());
        }
        self.bos.push(Bo { handle, lease: Lease::None, bytes: bytes as usize });
        let mapping = self.map(handle, bytes, permissions)?;
        let mut cpu = NativeAdrenoAbiBoCpuMapReply::default();
        // A truncated response can hide a successful lease. Never guess its
        // token or issue BO_FREE against an uncertain lease.
        self.bos.last_mut().unwrap().lease = Lease::Unknown;
        request(&mut self.queue.io, method::BO_CPU_MAP, as_bytes(&NativeAdrenoAbiBoCpuMap { handle }),
                as_bytes_mut(&mut cpu))?;
        if cpu.token <= 0x8000_0000 || cpu.reserved != 0 || cpu.bytes != bytes ||
           self.bos.iter().any(|b| matches!(b.lease, Lease::Active { token, .. } if token == cpu.token)) {
            return Err(Error::AbiMismatch("invalid Sweet CPU lease").into());
        }
        let bo = self.bos.last_mut().unwrap();
        bo.lease = Lease::Active { token: cpu.token, view: None };
        let (ptr, len) = self.queue.io.map_cpu_view(cpu.token)?;
        bo.lease = Lease::Active { token: cpu.token, view: Some(ptr) };
        if ptr.is_null() || len < bo.bytes || ptr.addr().checked_add(bo.bytes).is_none() {
            return Err(Error::AbiMismatch("invalid Sweet CPU mapping").into());
        }
        Ok(mapping)
    }

    pub fn submit(&mut self, batch: &[u8], upload: Option<(&Texture, &[u8])>, dst: &Texture,
                  ib: &Mapping) -> Result<u64, CopyError> {
        self.queue.idle()?; // before touching even the first source byte
        let [source, _, command] = self.bos.as_mut_slice() else { return Err(CopyError::InvalidLayout) };
        if let Some((src, pixels)) = upload {
            let row = src.descriptor.width as usize * 4;
            let pitch = src.descriptor.stride_bytes as usize;
            for (s, d) in pixels.chunks_exact(row).zip(source.view_mut().chunks_exact_mut(pitch)) {
                d[..row].copy_from_slice(s);
            }
        }
        self.queue.submit(batch, upload.map(|(src, _)| src), dst, ib, 0, command.view_mut())
    }

    pub fn read(&mut self, timeout_ns: u64, dst: &Texture, pixels: &mut [u8])
        -> Result<(), CopyError> {
        self.queue.wait(timeout_ns)?;
        let row = dst.descriptor.width as usize * 4;
        let pitch = dst.descriptor.stride_bytes as usize;
        for (s, d) in self.bos[1].view_mut().chunks_exact(pitch).zip(pixels.chunks_exact_mut(row)) {
            d.copy_from_slice(&s[..row]);
        }
        Ok(())
    }
}

impl Bo {
    fn view_mut(&mut self) -> &mut [u8] {
        let Lease::Active { view: Some(view), .. } = self.lease else { unreachable!() };
        // SAFETY: only reached after all three distinct, zeroed WC mappings
        // succeeded, while idle. Never expose the 16 KiB CPU page tail.
        unsafe { std::slice::from_raw_parts_mut(view, self.bytes) }
    }
}

impl Drop for Owned {
    fn drop(&mut self) {
        let idle = self.queue.idle().is_ok();
        let io = &mut self.queue.io;
        for b in self.bos.iter().rev() {
            // Unmap looks up the descriptor by token. Never revoke the token
            // first, even if unmap fails. Close owns all unresolved state.
            match b.lease {
                Lease::None => (),
                Lease::Unknown => continue,
                Lease::Active { token, view } => {
                    if let Some(ptr) = view {
                        if io.unmap_cpu_view(token, ptr).is_err() { continue; }
                    }
                    let end = NativeAdrenoAbiBoCpuUnmap { handle: b.handle, token, reserved: 0 };
                    if request(io, method::BO_CPU_UNMAP, as_bytes(&end), &mut []).is_err() { continue; }
                }
            }
            if idle {
                let free = NativeAdrenoAbiBoFree { handle: b.handle };
                let _ = request(io, method::BO_FREE, as_bytes(&free), &mut []);
            }
        }
        // Pending or uncertain: Sweet::drop closes the connection. 0310
        // drains once or defers all GPU mappings until CP retirement.
    }
}
