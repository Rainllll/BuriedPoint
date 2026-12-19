//! BuriedPoint event SDK. A client owns a persistent queue and one worker thread.
//! See [`Client::report`] for acceptance and [`Client::flush`] for durability.
#![deny(unsafe_op_in_unsafe_fn)]

mod config;
mod event;
mod ffi;
mod http;
mod storage;
mod worker;

pub use config::{Config, UploadConfig};

use std::path::Path;
use std::sync::mpsc;
use std::thread::JoinHandle;

use event::Event;
use tokio::sync::watch;
use worker::Command;

pub type Result<T> = std::result::Result<T, Error>;

#[derive(Debug, thiserror::Error)]
pub enum Error {
    #[error("invalid {0}")]
    Invalid(&'static str),
    #[error("event queue is full")]
    QueueFull,
    #[error("event worker stopped")]
    Stopped,
    #[error("I/O: {0}")]
    Io(#[from] std::io::Error),
    #[error("SQLite: {0}")]
    Database(#[from] rusqlite::Error),
    #[error("HTTP client initialization: {0}")]
    Http(#[from] reqwest::Error),
    #[error("event serialization: {0}")]
    Json(#[from] serde_json::Error),
}

/// Thread-safe. Share one client per working directory, e.g. via `Arc`.
/// No runtime is required in the calling application.
pub struct Client {
    commands: Option<flume::Sender<Command>>,
    settings: watch::Sender<UploadConfig>,
    thread: Option<JoinHandle<Result<()>>>,
}

impl Client {
    /// Opens `work_dir/buried/buried.db` and resumes any pending uploads.
    /// Returns only once the worker and database are ready.
    pub fn open(work_dir: impl AsRef<Path>, config: Config) -> Result<Self> {
        let dir = storage::directory(work_dir.as_ref())?;
        Self::open_dir(dir, config)
    }

    fn open_dir(dir: std::path::PathBuf, config: Config) -> Result<Self> {
        let endpoint = config.validate()?;
        let (tx, rx) = flume::bounded(4096);
        let (settings, changes) = watch::channel(config.upload);
        let (ready, started) = mpsc::channel();
        let thread = std::thread::Builder::new()
            .name("buried".into())
            .spawn(move || worker::run(dir, config, endpoint, rx, changes, ready))?;
        if started.recv().is_err() {
            thread.join().map_err(|_| Error::Stopped)??;
            return Err(Error::Stopped);
        }
        Ok(Self {
            commands: Some(tx),
            settings,
            thread: Some(thread),
        })
    }

    /// Accepts an event for asynchronous persistence. Higher priorities upload first.
    /// On overload returns [`Error::QueueFull`] without discarding earlier events.
    pub fn report(&self, title: &str, data: &str, priority: u32) -> Result<()> {
        self.sender()?
            .try_send(Command::Report(Event::new(title, data, priority)))
            .map_err(|e| match e {
                flume::TrySendError::Full(_) => Error::QueueFull,
                flume::TrySendError::Disconnected(_) => Error::Stopped,
            })
    }

    /// Waits for preceding events to commit locally. Does not force a network upload.
    pub fn flush(&self) -> Result<()> {
        let (done, result) = mpsc::channel();
        let sender = self.sender()?;
        sender
            .send(Command::Flush(done))
            .map_err(|_| Error::Stopped)?;
        // A failed writer can leave the barrier queued in flume. The queue
        // retains its mpsc sender until the client itself is dropped.
        loop {
            match result.recv_timeout(std::time::Duration::from_millis(100)) {
                Ok(()) => return Ok(()),
                Err(mpsc::RecvTimeoutError::Timeout) if !sender.is_disconnected() => {}
                Err(_) => return result.try_recv().map_err(|_| Error::Stopped),
            }
        }
    }

    /// Atomically updates both settings. Zero leaves the corresponding value unchanged.
    pub fn set_upload_config(&self, batch_size: u32, interval_ms: u32) -> Result<()> {
        if self.sender()?.is_disconnected() {
            return Err(Error::Stopped);
        }
        UploadConfig::validate_update(batch_size, interval_ms)?;
        self.settings.send_if_modified(|current| {
            let old = *current;
            if batch_size != 0 {
                current.batch_size = batch_size;
            }
            if interval_ms != 0 {
                current.interval_ms = interval_ms;
            }
            *current != old
        });
        Ok(())
    }

    pub fn upload_config(&self) -> UploadConfig {
        *self.settings.borrow()
    }

    /// Stops uploads, drains accepted writes and joins the worker. Unlike Drop,
    /// this reports e.g. a permanent SQLite write failure to the caller.
    pub fn close(mut self) -> Result<()> {
        self.shutdown()
    }

    fn sender(&self) -> Result<&flume::Sender<Command>> {
        self.commands.as_ref().ok_or(Error::Stopped)
    }

    fn shutdown(&mut self) -> Result<()> {
        // The worker sees disconnection only after the last sender has gone.
        self.commands.take();
        if let Some(thread) = self.thread.take() {
            thread.join().map_err(|_| Error::Stopped)??;
        }
        Ok(())
    }
}

impl Drop for Client {
    fn drop(&mut self) {
        let _ = self.shutdown();
    }
}
