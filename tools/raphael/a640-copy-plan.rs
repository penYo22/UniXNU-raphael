// Build real frozen CommandBatch records with NativeMetal's unmodified planner.
#[path = "../../native-metal/a640/lib.rs"]
mod a640;
use backend_xnu_adreno::{
    XnuAdrenoError, abi::{NATIVE_ADRENO_TUNNEL_MAGIC, method}, transport::XnuAdrenoTransport,
};
use metal_plan::{CacheAction, CacheOwnershipTracker, CommandPlan, MemoryLimits, RenderPassDescriptor, ResourceRegistry};
use native_metal_schema::{
    BackendKind, CoherencyMode, CommandOpcode, ImageLayout, LoadAction, NmGpuAddress, NmResourceDescriptor,
    NmResourceToken, NmVisibilityContract, PixelFormat, ResourceKind, visibility_flags,
};
use a640::{Clear, CopyError, CopySession, queue::{CopyQueue, Mapping, Texture}};

#[unsafe(no_mangle)]
unsafe extern "C" fn a640_test_plan(full: bool, opcode: u16, output: *mut u8, capacity: usize) -> usize {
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
    plan.set_chip_id(0x0604_0001);
    let mut cache = CacheOwnershipTracker::default();
    let pass = opcode == CommandOpcode::BeginPass as u16;
    let expected: &[CacheAction] = if pass {
        let rp = RenderPassDescriptor::sysmem_single_color(dst, w, h, LoadAction::Clear,
            [0.25f32, 0.5, 0.75, 1.0].map(f32::to_bits));
        plan.begin_render_pass_with_desc(rp, true).unwrap();
        plan.end_render_pass().unwrap();
        &[CacheAction::MakeGpuVisible(dst)]
    } else if opcode == CommandOpcode::BlitClearTexture as u16 {
        plan.blit_clear_texture(dst, [64, 128, 191, 255]);
        &[]
    } else {
        assert_eq!(opcode, CommandOpcode::BlitCopyTexture as u16);
        plan.blit_copy_texture(src, dst, w, h);
        cache.mark_cpu_written(src);
        &[CacheAction::MakeGpuVisible(src)]
    };
    let batch = plan.freeze_to_batch(&reg, &mut cache, 1).unwrap();
    assert_eq!(batch.command_count, if pass { 2 } else { 1 });
    assert_eq!(batch.required_cache_actions, expected);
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
    let mut q = CopyQueue::open(Replay { client, submits: 0 }, 7).unwrap();
    let src = Some(src);
    assert!(matches!(q.submit(&batch[..8], src, dst, ib, offset, cpu), Err(CopyError::Encode(-4))));
    let ticket = q.submit(batch, src, dst, ib, offset, cpu).unwrap();
    assert!(ticket > u32::MAX as u64);
    assert!(matches!(q.wait(0), Err(CopyError::Transport(XnuAdrenoError::IoKitError { method: method::WAIT_FENCE, .. }))));
    assert!(matches!(q.submit(&[], src, dst, ib, offset, cpu), Err(CopyError::Pending(f)) if f == ticket));
    q.wait(5_000_000).unwrap();
    assert!(matches!(q.submit(batch, src, dst, ib, offset, cpu), Err(CopyError::Transport(XnuAdrenoError::AbiMismatch(_)))));
    assert!(matches!(q.submit(batch, src, dst, ib, offset, cpu), Err(CopyError::UnknownSubmission)));
    assert!(matches!(q.wait(0), Err(CopyError::UnknownSubmission)));
}

#[unsafe(no_mangle)]
extern "C" fn a640_test_session(full: bool, open_failure: bool, lost: bool, abandon: bool, stale: bool) {
    let (format, w, h, src_stride, dst_stride) = if full {
        (PixelFormat::Bgra8Unorm, 1080, 2340, 4352, 4608)
    } else {
        (PixelFormat::Rgba8Unorm, 32, 16, 256, 320)
    };
    assert!(matches!(CopySession::open(format, w, h, src_stride - 1, dst_stride), Err(CopyError::InvalidLayout)));
    let session = CopySession::open(format, w, h, src_stride, dst_stride);
    if open_failure { assert!(session.is_err()); return; }
    let mut session = session.unwrap();
    let mut input: Vec<u8> = (0..w * h * 4).map(|n| (n ^ (n >> 8) ^ (n >> 16)) as u8).collect();
    let mut output = vec![0x4f; input.len()];
    assert!(matches!(session.finish(0, &mut output), Err(CopyError::NoSubmission)));
    assert!(matches!(session.submit(&input[1..]), Err(CopyError::InvalidLayout)));
    let result = session.submit(&input);
    if lost {
        assert!(matches!(result, Err(CopyError::Transport(XnuAdrenoError::AbiMismatch(_)))));
        assert!(matches!(session.submit(&output), Err(CopyError::UnknownSubmission)));
        assert!(matches!(session.finish(0, &mut output), Err(CopyError::UnknownSubmission)));
        return;
    }
    let ticket = result.unwrap();
    assert!(matches!(session.finish(0, &mut output[1..]), Err(CopyError::InvalidLayout)));
    assert!(matches!(session.finish(0, &mut output), Err(CopyError::Transport(XnuAdrenoError::IoKitError {
        method: method::WAIT_FENCE, .. }))));
    assert!(output.iter().all(|b| *b == 0x4f));
    assert!(matches!(session.submit(&output), Err(CopyError::Pending(f)) if f == ticket));
    if abandon { return; }
    session.finish(5_000_000, &mut output).unwrap();
    assert!(input == output);
    assert!(matches!(session.finish(0, &mut output), Err(CopyError::NoSubmission)));
    for b in &mut input { *b ^= 0xff; }
    let second = session.submit(&input);
    if stale {
        assert!(matches!(second, Err(CopyError::UnknownSubmission)));
        assert!(matches!(session.finish(0, &mut output), Err(CopyError::UnknownSubmission)));
        assert!(matches!(session.submit(&output), Err(CopyError::UnknownSubmission)));
        return;
    }
    assert!(second.unwrap() > ticket);
    session.finish(5_000_000, &mut output).unwrap();
    assert!(input == output);
}

#[unsafe(no_mangle)]
extern "C" fn a640_test_clears(bgra: bool, w: u32, h: u32, src_pitch: u32, dst_pitch: u32, lost: bool, stale: bool) {
    let format = if bgra { PixelFormat::Bgra8Unorm } else { PixelFormat::Rgba8Unorm };
    let mut session = CopySession::open(format, w, h, src_pitch, dst_pitch).unwrap();
    let n = (w * h) as usize;
    let input = [0x56, 0x78, 0xa3, 0xcd].repeat(n);
    let mut out = vec![0xa5; 4 * n];
    let mut last = 0;
    for (index, (op, mut expected)) in [
        (Clear::Texture([7, 139, 253, 0]), [7, 139, 253, 0]),
        (Clear::RenderPass([0.25, 0.5, 0.75, 0.125]), [64, 128, 191, 32]),
        (Clear::RenderPass([f32::NAN, f32::NEG_INFINITY, f32::INFINITY, 1.25]), [0, 0, 255, 255]),
        (Clear::RenderPass([-0.125, 0.0, 1.0, 0.5]), [0, 0, 255, 128]),
    ].into_iter().enumerate() {
        let result = session.clear(op);
        if lost || (stale && index == 1) {
            if lost {
                assert!(matches!(result, Err(CopyError::Transport(XnuAdrenoError::AbiMismatch(_)))));
            } else {
                assert!(matches!(result, Err(CopyError::UnknownSubmission)));
            }
            assert!(matches!(session.clear(Clear::Texture([0; 4])), Err(CopyError::UnknownSubmission)));
            assert!(matches!(session.submit(&input), Err(CopyError::UnknownSubmission)));
            assert!(matches!(session.finish(0, &mut out), Err(CopyError::UnknownSubmission)));
            return;
        }
        let ticket = result.unwrap();
        assert!(ticket > last);
        out.fill(0xa5);
        assert!(matches!(session.finish(0, &mut out), Err(CopyError::Transport(XnuAdrenoError::IoKitError {
            method: method::WAIT_FENCE, .. }))));
        assert!(out.iter().all(|&x| x == 0xa5));
        assert!(matches!(session.submit(&input), Err(CopyError::Pending(t)) if t == ticket));
        assert!(matches!(session.clear(Clear::Texture([0; 4])), Err(CopyError::Pending(t)) if t == ticket));
        session.finish(5_000_000, &mut out).unwrap();
        if bgra { expected.swap(0, 2); }
        assert!(out == expected.repeat(n));
        last = ticket;
        if index == 1 || index == 3 {
            last = session.submit(&input).unwrap();
            assert!(last > ticket);
            assert!(matches!(session.clear(Clear::Texture([0; 4])), Err(CopyError::Pending(t)) if t == last));
            session.finish(5_000_000, &mut out).unwrap();
            assert!(out == input);
        }
    }
}
