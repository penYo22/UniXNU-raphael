//! C entry points for the linear A640 backend. See a640.h for pointer lifetimes.
use super::{Clear, CopyError, CopySession, PixelFormat};
use std::{ptr, slice};

fn error(e: CopyError) -> i32 {
    match e {
        CopyError::InvalidLayout => -1,
        CopyError::Transport(_) => -2,
        CopyError::Encode(_) => -3,
        CopyError::Pending(_) => -4,
        CopyError::UnknownSubmission => -5,
        CopyError::NoSubmission => -6,
        CopyError::Planner => -7,
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn a640_open(format: u32, width: u32, height: u32, src: u32, dst: u32,
                               out: *mut *mut CopySession) -> i32 {
    let Some(out) = (unsafe { out.as_mut() }) else { return -1 };
    *out = ptr::null_mut();
    let format = match format { 1 => PixelFormat::Rgba8Unorm, 2 => PixelFormat::Bgra8Unorm, _ => return -1 };
    match CopySession::open(format, width, height, src, dst) {
        Ok(session) => { *out = Box::into_raw(Box::new(session)); 0 }
        Err(e) => error(e),
    }
}

unsafe fn submit(session: *mut CopySession, ticket: *mut u64,
                 op: impl FnOnce(&mut CopySession) -> Result<u64, CopyError>) -> i32 {
    let Some(ticket) = (unsafe { ticket.as_mut() }) else { return -1 };
    *ticket = 0;
    let Some(s) = (unsafe { session.as_mut() }) else { return -1 };
    match op(s) {
        Ok(t) => { *ticket = t; 0 }
        Err(e) => error(e),
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn a640_copy(session: *mut CopySession, data: *const u8, len: usize, ticket: *mut u64) -> i32 {
    unsafe { submit(session, ticket, |s| {
        if data.is_null() || len != s.packed { return Err(CopyError::InvalidLayout); }
        s.submit(slice::from_raw_parts(data, len))
    }) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn a640_clear(session: *mut CopySession, rgba: *const [u8; 4], ticket: *mut u64) -> i32 {
    unsafe { submit(session, ticket, |s| {
        s.clear(Clear::Texture(*rgba.as_ref().ok_or(CopyError::InvalidLayout)?))
    }) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn a640_clear_pass(session: *mut CopySession, rgba: *const [f32; 4], ticket: *mut u64) -> i32 {
    unsafe { submit(session, ticket, |s| {
        s.clear(Clear::RenderPass(*rgba.as_ref().ok_or(CopyError::InvalidLayout)?))
    }) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn a640_finish(session: *mut CopySession, ns: u64, data: *mut u8, len: usize) -> i32 {
    let Some(s) = (unsafe { session.as_mut() }) else { return -1 };
    if data.is_null() || len != s.packed { return -1; }
    s.finish(ns, unsafe { slice::from_raw_parts_mut(data, len) }).map_or_else(error, |_| 0)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn a640_close(session: *mut CopySession) {
    if !session.is_null() { drop(unsafe { Box::from_raw(session) }); }
}
