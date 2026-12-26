//! Owned, fixed-layout A640 linear copy session. This does not register an
//! Apple Metal device. Link with copy.cpp and the three pinned Rust crates.
mod owned;
pub(crate) mod queue;
mod sweet;

use metal_plan::{CacheAction, CacheOwnershipTracker, CommandPlan, FrozenBatch, MemoryLimits, ResourceRegistry};
use native_metal_schema::{BackendKind, CoherencyMode, ImageLayout, NmGpuAddress, NmResourceDescriptor,
                          NmResourceToken, NmVisibilityContract, ResourceKind, visibility_flags};
use owned::{Owned, PAGE};
use queue::{Mapping, Texture};
use std::sync::atomic::{AtomicU64, Ordering};
pub use native_metal_schema::PixelFormat;
pub use queue::CopyError;

static NEXT_GENERATION: AtomicU64 = AtomicU64::new(1);

/// One dedicated connection. All three BOs, their immutable plan and leases
/// stay live until the connection closes. No user-controlled PM4 or handles.
pub struct CopySession {
    owned: Owned,
    src: Texture,
    dst: Texture,
    ib: Mapping,
    batch: FrozenBatch,
    packed: usize,
}

impl CopySession {
    /// Strides describe the two GPU surfaces, not the tightly packed CPU rows.
    pub fn open(format: PixelFormat, width: u32, height: u32, src_stride: u32, dst_stride: u32)
        -> Result<Self, CopyError> {
        if !matches!(format, PixelFormat::Rgba8Unorm | PixelFormat::Bgra8Unorm) ||
            !(1..=0x4000).contains(&width) || !(1..=0x4000).contains(&height) ||
            src_stride < width * 4 || dst_stride < width * 4 || (src_stride | dst_stride) & 63 != 0 ||
            src_stride >> 6 > 0x7fff || dst_stride >> 6 > 0xffff {
            return Err(CopyError::InvalidLayout);
        }
        let generation = NEXT_GENERATION.fetch_update(Ordering::Relaxed, Ordering::Relaxed,
            |g| g.checked_add(1)).map_err(|_| CopyError::Planner)?;
        let mut owned = Owned::open(generation)?;
        let mut registry = ResourceRegistry::new(generation, MemoryLimits::default());
        let mut texture = |id, stride: u32, access| -> Result<Texture, CopyError> {
            let bytes = u64::from(stride) * u64::from(height);
            let backing = owned.allocate(bytes, access)?;
            let descriptor = NmResourceDescriptor {
                token: NmResourceToken { id, generation: 1, kind: ResourceKind::Texture2D as u16, flags: 0 },
                gpu_addr: NmGpuAddress { va: backing.map.iova, address_space_generation: generation,
                    size_bytes: bytes, align_bytes: PAGE as u32, flags: 0 },
                visibility: NmVisibilityContract {
                    coherency_mode: CoherencyMode::NonCoherent as u32, cpu_access_mask: 3,
                    gpu_access_mask: access, capability_flags: visibility_flags::REQUIRES_CPU_CLEAN_BEFORE_GPU
                        | visibility_flags::REQUIRES_CPU_INVALIDATE_AFTER_GPU,
                },
                layout: ImageLayout::Linear as u16, pixel_format: format as u16,
                width, height, stride_bytes: stride,
            };
            registry.register_resource(descriptor, None, None).map_err(|_| CopyError::Planner)?;
            Ok(Texture { backing, descriptor })
        };
        let src = texture(1, src_stride, 1)?;
        let dst = texture(2, dst_stride, 3)?;
        let ib = owned.allocate(PAGE, 3)?;
        let (s, d) = (src.descriptor.token, dst.descriptor.token);
        let mut plan = CommandPlan::new(generation, BackendKind::XnuAdreno, 0, 0);
        plan.blit_copy_texture(s, d, width, height);
        let mut cache = CacheOwnershipTracker::default();
        cache.mark_cpu_written(s);
        let batch = plan.freeze_to_batch(&registry, &mut cache, 1).map_err(|_| CopyError::Planner)?;
        // The same two WC ownership transitions repeat on each exclusive use.
        // submit/wait order those accesses; never apply this to cached imports.
        if batch.required_cache_actions.as_slice() != [CacheAction::MakeGpuVisible(s)] ||
            cache.prepare_for_cpu_read(&dst.descriptor) != CacheAction::MakeCpuVisible(d) ||
            batch.leases.len() != 2 || !batch.leases.contains_token(s.id, s.generation) ||
            !batch.leases.contains_token(d.id, d.generation) {
            return Err(CopyError::Planner);
        }
        Ok(Self { owned, src, dst, ib, batch, packed: (width * height * 4) as usize })
    }

    /// Upload packed pixels. A busy or uncertain submission cannot touch the source or IB.
    pub fn submit(&mut self, pixels: &[u8]) -> Result<u64, CopyError> {
        if pixels.len() != self.packed { return Err(CopyError::InvalidLayout); }
        self.owned.submit(&self.batch.batch_bytes, &self.src, &self.dst, &self.ib, pixels)
    }

    /// A timeout leaves the job pending and the output untouched. Retry with
    /// another deadline or drop the entire session to transfer retirement to XNU.
    pub fn finish(&mut self, timeout_ns: u64, output: &mut [u8]) -> Result<(), CopyError> {
        if output.len() != self.packed { return Err(CopyError::InvalidLayout); }
        self.owned.read(timeout_ns, &self.dst, output)
    }
}
