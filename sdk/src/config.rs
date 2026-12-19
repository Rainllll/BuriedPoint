use crate::{Error, Result};
use reqwest::Url;
use serde_json::Value;
use std::time::Duration;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct UploadConfig {
    pub batch_size: u32,
    pub interval_ms: u32,
}

impl Default for UploadConfig {
    fn default() -> Self {
        Self {
            batch_size: 10,
            interval_ms: 5000,
        }
    }
}

impl UploadConfig {
    pub(crate) fn validate_update(batch: u32, ms: u32) -> Result<()> {
        if batch > 100 || (ms != 0 && !(100..=60_000).contains(&ms)) {
            return Err(Error::Invalid("upload settings"));
        }
        Ok(())
    }

    pub(crate) fn interval(self) -> Duration {
        Duration::from_millis(self.interval_ms.into())
    }
}

#[derive(Debug, Clone)]
pub struct Config {
    /// Absolute HTTP(S) URL, including the event path.
    pub endpoint: String,
    pub user_id: String,
    pub app_version: String,
    pub app_name: String,
    pub custom_data: Value,
    pub upload: UploadConfig,
}

impl Config {
    pub fn new(endpoint: impl Into<String>) -> Self {
        Self {
            endpoint: endpoint.into(),
            user_id: String::new(),
            app_version: String::new(),
            app_name: String::new(),
            custom_data: Value::Object(Default::default()),
            upload: UploadConfig::default(),
        }
    }

    pub(crate) fn validate(&self) -> Result<Url> {
        let url = Url::parse(&self.endpoint).map_err(|_| Error::Invalid("endpoint"))?;
        if !matches!(url.scheme(), "http" | "https")
            || !url.has_host()
            || !url.username().is_empty()
            || url.password().is_some()
            || url.fragment().is_some()
            || url.port() == Some(0)
        {
            return Err(Error::Invalid("endpoint"));
        }
        if self.upload.batch_size == 0 || self.upload.interval_ms == 0 {
            return Err(Error::Invalid("upload settings"));
        }
        UploadConfig::validate_update(self.upload.batch_size, self.upload.interval_ms)?;
        Ok(url)
    }
}
