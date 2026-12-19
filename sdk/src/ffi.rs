//! C ABI declared in include/buried.h. The only borrowed foreign memory is the
//! input strings/configuration and the two optional output integers.
use crate::{storage, Client, Config, Error, Result};
use std::collections::HashMap;
use std::ffi::{c_char, c_void, CStr};
use std::panic::catch_unwind;
use std::path::{Path, PathBuf};
use std::ptr;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{LazyLock, Mutex, OnceLock, RwLock};

#[repr(C)]
pub struct BuriedConfig {
    host: *const c_char,
    port: *const c_char,
    topic: *const c_char,
    user_id: *const c_char,
    app_version: *const c_char,
    app_name: *const c_char,
    custom_data: *const c_char,
    upload_batch_size: u32,
    upload_interval_ms: u32,
}

struct Handle {
    dir: PathBuf,
    start: Mutex<()>,
    client: OnceLock<Client>,
}

// Opaque tokens are never dereferenced. Removing one waits for active calls
// under the read lock, then drains its worker outside the registry lock.
static NEXT: AtomicUsize = AtomicUsize::new(1);
static HANDLES: LazyLock<RwLock<HashMap<usize, Handle>>> = LazyLock::new(Default::default);

type Token = *mut c_void;

fn call(token: Token, f: impl FnOnce(&Handle) -> Result<()> + std::panic::UnwindSafe) -> i32 {
    let result = catch_unwind(|| {
        let handles = HANDLES.read().map_err(|_| Error::Stopped)?;
        let handle = handles.get(&token.addr()).ok_or(Error::Invalid("handle"))?;
        f(handle)
    });
    match result {
        Ok(Ok(())) => 0,
        Ok(Err(Error::Invalid(_))) => 1,
        Ok(Err(_)) => 2,
        Err(_) => -1,
    }
}

impl Handle {
    fn running(&self) -> Result<&Client> {
        self.client.get().ok_or(Error::Stopped)
    }
}

// SAFETY: the caller supplies a NUL-terminated string valid for the duration
// of the enclosing C call. No reference is retained in the queue.
unsafe fn text<'a>(s: *const c_char) -> Result<&'a str> {
    if s.is_null() {
        return Err(Error::Invalid("null string"));
    }
    unsafe { CStr::from_ptr(s) }
        .to_str()
        .map_err(|_| Error::Invalid("UTF-8"))
}

unsafe fn config_from_c(raw: &BuriedConfig) -> Result<Config> {
    // SAFETY: Buried_Start requires all non-null strings to remain valid.
    let optional = |p: *const c_char| {
        if p.is_null() {
            Ok("")
        } else {
            unsafe { text(p) }
        }
    };
    let host = optional(raw.host)?;
    let port = optional(raw.port)?
        .parse::<u16>()
        .map_err(|_| Error::Invalid("port"))?;
    let topic = optional(raw.topic)?.trim_start_matches('/');
    let (scheme, host) = host.split_once("://").unwrap_or(("http", host));
    if !matches!(scheme, "http" | "https")
        || host.is_empty()
        || port == 0
        || host.contains(['/', '?', '#', '@', '\\'])
        || host.chars().any(char::is_whitespace)
        || topic.chars().any(char::is_control)
    {
        return Err(Error::Invalid("server address"));
    }
    let mut config = Config::new(format!("{scheme}://{host}:{port}/{topic}"));
    config.app_name = optional(raw.app_name)?.to_owned();
    config.app_version = optional(raw.app_version)?.to_owned();
    config.user_id = optional(raw.user_id)?.to_owned();
    let custom = optional(raw.custom_data)?;
    if !custom.is_empty() {
        config.custom_data =
            serde_json::from_str(custom).map_err(|_| Error::Invalid("custom_data"))?;
    }
    if raw.upload_batch_size != 0 {
        config.upload.batch_size = raw.upload_batch_size;
    }
    if raw.upload_interval_ms != 0 {
        config.upload.interval_ms = raw.upload_interval_ms;
    }
    Ok(config)
}

#[no_mangle]
pub unsafe extern "C" fn Buried_Create(work_dir: *const c_char) -> Token {
    catch_unwind(|| {
        // SAFETY: see Buried_Create in buried.h.
        let dir = storage::directory(Path::new(unsafe { text(work_dir) }.ok()?)).ok()?;
        let handle = Handle {
            dir,
            start: Mutex::new(()),
            client: OnceLock::new(),
        };
        let id = NEXT
            .fetch_update(Ordering::Relaxed, Ordering::Relaxed, |n| n.checked_add(1))
            .ok()?;
        HANDLES.write().ok()?.insert(id, handle);
        Some(ptr::without_provenance_mut(id))
    })
    .ok()
    .flatten()
    .unwrap_or(ptr::null_mut())
}

#[no_mangle]
pub extern "C" fn Buried_Destroy(token: Token) {
    let _ = catch_unwind(|| {
        let handle = HANDLES
            .write()
            .ok()
            .and_then(|mut map| map.remove(&token.addr()));
        drop(handle);
    });
}

#[no_mangle]
pub unsafe extern "C" fn Buried_Start(token: Token, raw: *const BuriedConfig) -> i32 {
    call(token, |handle| {
        // SAFETY: the caller owns the configuration until this function returns.
        let raw = unsafe { raw.as_ref() }.ok_or(Error::Invalid("configuration"))?;
        let _guard = handle.start.lock().map_err(|_| Error::Stopped)?;
        if handle.client.get().is_some() {
            return Err(Error::Stopped);
        }
        let config = unsafe { config_from_c(raw) }?;
        let client = Client::open_dir(handle.dir.clone(), config)?;
        handle.client.set(client).map_err(|_| Error::Stopped)
    })
}

#[no_mangle]
pub unsafe extern "C" fn Buried_Report(
    token: Token,
    title: *const c_char,
    data: *const c_char,
    priority: u32,
) -> i32 {
    call(token, |handle| {
        // SAFETY: strings are copied before returning to the caller.
        let (title, data) = unsafe { (text(title)?, text(data)?) };
        handle.running()?.report(title, data, priority)
    })
}

#[no_mangle]
pub extern "C" fn Buried_SetUploadConfig(token: Token, batch: u32, interval: u32) -> i32 {
    call(token, |handle| {
        // Existing callers expect 2 for a range error on this particular API.
        handle
            .running()?
            .set_upload_config(batch, interval)
            .map_err(|_| Error::Stopped)
    })
}

#[no_mangle]
pub unsafe extern "C" fn Buried_GetUploadConfig(
    token: Token,
    batch: *mut u32,
    interval: *mut u32,
) -> i32 {
    call(token, |handle| {
        let config = handle.running()?.upload_config();
        // SAFETY: each non-null output points to a writable uint32_t.
        unsafe {
            if !batch.is_null() {
                batch.write(config.batch_size);
            }
            if !interval.is_null() {
                interval.write(config.interval_ms);
            }
        }
        Ok(())
    })
}

#[no_mangle]
pub extern "C" fn Buried_Flush(token: Token) -> i32 {
    call(token, |handle| handle.running()?.flush())
}
