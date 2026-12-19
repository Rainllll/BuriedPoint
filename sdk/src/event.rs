use crate::Config;
use chrono::{DateTime, Local, Utc};
use serde::Serialize;
use std::sync::LazyLock;
use sysinfo::{ProcessRefreshKind, ProcessesToUpdate, System};
use uuid::Uuid;

pub(crate) fn id() -> String {
    Uuid::new_v4().simple().to_string()
}

#[cfg(windows)]
pub(crate) fn legacy_device_id() -> Option<String> {
    use winreg::{enums::HKEY_CURRENT_USER, RegKey};
    RegKey::predef(HKEY_CURRENT_USER)
        .open_subkey(r"Software\Buried")
        .ok()?
        .get_value::<String, _>("device_id")
        .ok()
}

#[cfg(not(windows))]
pub(crate) fn legacy_device_id() -> Option<String> {
    let path = std::path::PathBuf::from(std::env::var_os("HOME")?).join(".buried_config");
    std::fs::read_to_string(path)
        .ok()?
        .lines()
        .find_map(|line| line.strip_prefix("device_id=").map(str::to_owned))
}

#[derive(Serialize)]
struct ProcessInfo {
    system_version: String,
    device_name: String,
    process_time: String,
    lifecycle_id: String,
}

static PROCESS: LazyLock<ProcessInfo> = LazyLock::new(|| {
    let mut system = System::new();
    let pid = sysinfo::Pid::from_u32(std::process::id());
    system.refresh_processes_specifics(
        ProcessesToUpdate::Some(&[pid]),
        true,
        ProcessRefreshKind::nothing(),
    );
    let start = system
        .process(pid)
        .and_then(|p| DateTime::from_timestamp(p.start_time() as i64, 0))
        .unwrap_or_else(Utc::now);
    ProcessInfo {
        system_version: System::kernel_version().unwrap_or_default(),
        device_name: System::host_name().unwrap_or_default(),
        process_time: start
            .with_timezone(&Local)
            .format("%Y-%m-%d %H:%M:%S%.3f")
            .to_string(),
        lifecycle_id: id(),
    }
});

#[derive(Serialize)]
pub(crate) struct Metadata {
    user_id: String,
    app_version: String,
    app_name: String,
    custom_data: serde_json::Value,
    device_id: String,
    buried_version: &'static str,
    #[serde(flatten)]
    process: &'static ProcessInfo,
}

impl Metadata {
    pub(crate) fn new(config: Config, device_id: String) -> Self {
        Self {
            user_id: config.user_id,
            app_version: config.app_version,
            app_name: config.app_name,
            custom_data: config.custom_data,
            device_id,
            buried_version: env!("CARGO_PKG_VERSION"),
            process: &PROCESS,
        }
    }
}

#[derive(Serialize)]
pub(crate) struct Event {
    title: String,
    data: String,
    pub priority: u32,
    #[serde(skip)]
    pub created: DateTime<Utc>,
}

impl Event {
    pub(crate) fn new(title: &str, data: &str, priority: u32) -> Self {
        Self {
            title: title.into(),
            data: data.into(),
            priority,
            created: Utc::now(),
        }
    }

    pub(crate) fn encode(&self, metadata: &Metadata) -> serde_json::Result<Vec<u8>> {
        // Keep the original string-valued data field and ctime timestamp on the wire.
        #[derive(Serialize)]
        struct Record<'a> {
            #[serde(flatten)]
            metadata: &'a Metadata,
            #[serde(flatten)]
            event: &'a Event,
            timestamp: String,
            report_id: String,
        }
        serde_json::to_vec(&Record {
            metadata,
            event: self,
            timestamp: self
                .created
                .with_timezone(&Local)
                .format("%a %b %e %T %Y\n")
                .to_string(),
            report_id: id(),
        })
    }
}
