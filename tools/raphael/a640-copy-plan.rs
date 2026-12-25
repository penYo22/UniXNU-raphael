// Build real frozen CommandBatch records with NativeMetal's unmodified planner.
#[path = "../../native-metal/a640/queue.rs"]
mod queue;
use backend_xnu_adreno::{
    XnuAdrenoError, abi::{NATIVE_ADRENO_TUNNEL_MAGIC, method}, transport::XnuAdrenoTransport,
};
use metal_plan::{CacheAction, CacheOwnershipTracker, CommandPlan, MemoryLimits, ResourceRegistry};
use native_metal_schema::{
    BackendKind, CoherencyMode, ImageLayout, NmGpuAddress, NmResourceDescriptor,
    NmResourceToken, NmVisibilityContract, PixelFormat, ResourceKind, visibility_flags,
};
use queue::{CopyError, CopyQueue, Mapping, Texture};

#[unsafe(no_mangle)]
unsafe extern "C" fn a640_test_plan(full: bool, output: *mut u8, capacity: usize) -> usize {
    let (format, w, h, src_stride, dst_stride, dst_va) = if full {
        (PixelFormat::Bgra8Unorm, 1080, 2340, 4352, 4608, 0x8200_0000u64)
    } else {
        (PixelFormat::Rgba8Unorm, 32, 16, 256, 320, 0x8002_5000)
    };
    let mut reg = ResourceRegistry::new(7, MemoryLimits::default());
    let mut texture = |id, va, stride, access| {
        reg.register_resource(
            NmResourceDescriptor {
                token: NmResourceToken { id, generation: 3, kind: ResourceKind::Texture2D as u16, flags: 0 },
                gpu_addr: NmGpuAddress {
                    va, address_space_generation: 7, size_bytes: u64::from(h * stride),
                    align_bytes: 4096, flags: 0,
                },
                visibility: NmVisibilityContract {
                    coherency_mode: CoherencyMode::NonCoherent as u32, cpu_access_mask: 3,
                    gpu_access_mask: access, capability_flags: visibility_flags::REQUIRES_CPU_CLEAN_BEFORE_GPU
                        | visibility_flags::REQUIRES_CPU_INVALIDATE_AFTER_GPU,
                },
                layout: ImageLayout::Linear as u16, pixel_format: format as u16,
                width: w, height: h, stride_bytes: stride,
            }, None, None,
        ).unwrap()
    };
    let src = texture(10, 0x8000_5000, src_stride, 1);
    let dst = texture(20, dst_va, dst_stride, 3);
    let mut plan = CommandPlan::new(640, BackendKind::XnuAdreno, 0, 0);
    plan.blit_copy_texture(src, dst, w, h);
    let mut cache = CacheOwnershipTracker::default();
    cache.mark_cpu_written(src);
    let batch = plan.freeze_to_batch(&reg, &mut cache, 1).unwrap();
    assert_eq!(batch.command_count, 1);
    assert!(batch.required_cache_actions.contains(&CacheAction::MakeGpuVisible(src)));
    assert_eq!(cache.prepare_for_cpu_read(&reg.get_live(dst).unwrap().descriptor), CacheAction::MakeCpuVisible(dst));
    let n = batch.batch_bytes.len();
    assert!(n <= capacity);
    unsafe { std::ptr::copy_nonoverlapping(batch.batch_bytes.as_ptr(), output, n); }
    n
}

unsafe extern "C" {
    fn a640_test_call(client: usize, input: *const u8, len: usize, out: *mut u8, cap: usize) -> i32;
}

struct Replay { client: usize, submits: u32 }
impl XnuAdrenoTransport for Replay {
    fn call_tunnel(&mut self, op: u32, input: &[u8], out: &mut [u8]) -> Result<usize, XnuAdrenoError> {
        let mut wire = NATIVE_ADRENO_TUNNEL_MAGIC.to_le_bytes().to_vec();
        wire.extend_from_slice(&op.to_le_bytes());
        wire.extend_from_slice(input);
        let status = unsafe { a640_test_call(self.client, wire.as_ptr(), wire.len(), out.as_mut_ptr(), out.len()) };
        if status != 0 { return Err(XnuAdrenoError::IoKitError { method: op, status }); }
        if op == method::SUBMIT {
            self.submits += 1;
            if self.submits == 2 { return Ok(4); } // the CP saw it; client received a truncated ticket
        }
        Ok(out.len())
    }
    fn map_cpu_view(&mut self, _: u32) -> Result<(*mut u8, usize), XnuAdrenoError> { unreachable!() }
    fn unmap_cpu_view(&mut self, _: u32, _: *mut u8) -> Result<(), XnuAdrenoError> { unreachable!() }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn a640_test_queue(client: usize, bytes: *const u8, len: usize, src: &Texture,
                                    dst: &Texture, ib: &Mapping, offset: u64, view: *mut u8, capacity: usize) {
    let batch = unsafe { std::slice::from_raw_parts(bytes, len) };
    let cpu = unsafe { std::slice::from_raw_parts_mut(view, capacity) };
    let mut io = Replay { client, submits: 0 };
    let mut q = CopyQueue::open(&mut io, 7, ib, cpu, offset).unwrap();
    assert!(matches!(q.submit(&batch[..8], src, dst), Err(CopyError::Encode(-4))));
    let ticket = q.submit(batch, src, dst).unwrap();
    assert!(ticket > u32::MAX as u64);
    assert!(matches!(q.wait(0), Err(CopyError::Transport(XnuAdrenoError::IoKitError { method: method::WAIT_FENCE, .. }))));
    assert!(matches!(q.submit(&[], src, dst), Err(CopyError::Pending(f)) if f == ticket));
    q.wait(5_000_000).unwrap();
    assert!(matches!(q.submit(batch, src, dst), Err(CopyError::Transport(XnuAdrenoError::AbiMismatch(_)))));
    assert!(matches!(q.submit(batch, src, dst), Err(CopyError::UnknownSubmission)));
    assert!(matches!(q.wait(0), Err(CopyError::UnknownSubmission)));
    assert_eq!(io.submits, 2);
}
