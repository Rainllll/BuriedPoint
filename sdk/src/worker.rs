use crate::event::Event;
use crate::http::{Outcome, Uploader};
use crate::storage::Store;
use crate::{Config, Error, Result, UploadConfig};
use flume::Receiver;
use reqwest::Url;
use std::path::PathBuf;
use std::sync::mpsc;
use std::time::Duration;
use tokio::sync::watch;
use tokio::task::JoinSet;
use tokio::time::{sleep_until, Instant};

pub(crate) enum Command {
    Report(Event),
    Flush(mpsc::Sender<()>),
}

pub(crate) fn run(
    dir: PathBuf,
    config: Config,
    endpoint: Url,
    commands: Receiver<Command>,
    changes: watch::Receiver<UploadConfig>,
    ready: mpsc::Sender<()>,
) -> Result<()> {
    let store = Store::open(&dir, config)?;
    let runtime = tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()?;
    runtime.block_on(async move {
        let uploader = Uploader::new(endpoint)?;
        ready.send(()).map_err(|_| Error::Stopped)?;
        serve(store, uploader, commands, changes).await
    })
}

// Keep each transaction bounded so continuous producers cannot starve network I/O.
// A flush is a FIFO barrier: signal it only after the preceding transaction commits.
fn persist(store: &mut Store, first: Command, commands: &Receiver<Command>) -> Result<()> {
    const MAX_WRITE: usize = 64;
    let mut events = Vec::with_capacity(MAX_WRITE);
    for item in std::iter::once(first)
        .chain(commands.try_iter())
        .take(MAX_WRITE)
    {
        match item {
            Command::Report(event) => events.push(event),
            Command::Flush(done) => {
                store.write(&events)?;
                let _ = done.send(());
                return Ok(());
            }
        }
    }
    store.write(&events)
}

struct Schedule {
    config: UploadConfig,
    next: Instant,
    limit: u32,
    retries: u32,
}

impl Schedule {
    fn new(config: UploadConfig) -> Self {
        Self {
            config,
            next: Instant::now() + config.interval(),
            limit: config.batch_size,
            retries: 0,
        }
    }

    fn update(&mut self, config: UploadConfig) {
        if self.config.interval_ms != config.interval_ms && self.retries == 0 {
            self.next = Instant::now() + config.interval();
        }
        if self.config.batch_size != config.batch_size {
            self.limit = config.batch_size;
        }
        self.config = config;
    }

    fn completed(&mut self, store: &mut Store, ids: &[i64], outcome: Outcome) -> Result<()> {
        match outcome {
            Outcome::Acknowledged => store.acknowledge(ids)?,
            Outcome::Split(status) if ids.len() == 1 => {
                // Keep a rejected row for inspection without blocking later events.
                store.reject(ids, &format!("HTTP {status}"))?;
            }
            Outcome::Split(_) => {
                self.limit = self.config.batch_size.min(ids.len() as u32 / 2);
                self.next = Instant::now();
                return Ok(());
            }
            Outcome::Retry => {
                let base = self.config.interval().max(Duration::from_secs(1));
                let delay = (base * (1 << self.retries.min(6))).min(Duration::from_secs(60));
                self.retries = self.retries.saturating_add(1);
                self.next = Instant::now() + delay;
                return Ok(());
            }
        }
        *self = Self::new(self.config);
        Ok(())
    }
}

async fn serve(
    mut store: Store,
    uploader: Uploader,
    commands: Receiver<Command>,
    mut changes: watch::Receiver<UploadConfig>,
) -> Result<()> {
    let mut schedule = Schedule::new(*changes.borrow_and_update());
    let mut requests = JoinSet::<(Vec<i64>, Outcome)>::new();
    // Exactly one in-flight batch. SQLite lives on this thread and is never
    // borrowed across an await, including while a slow server is responding.
    while !commands.is_disconnected() {
        tokio::select! {
            item = commands.recv_async() => {
                let Ok(first) = item else { break };
                persist(&mut store, first, &commands)?;
            }
            changed = changes.changed() => {
                if changed.is_err() { break; }
                schedule.update(*changes.borrow_and_update());
            }
            Some(result) = requests.join_next(), if !requests.is_empty() => {
                let (ids, outcome) = result.map_err(|_| Error::Stopped)?;
                schedule.completed(&mut store, &ids, outcome)?;
            }
            _ = sleep_until(schedule.next), if requests.is_empty() => {
                if let Some(batch) = store.batch(schedule.limit)? {
                    requests.spawn(uploader.clone().upload(batch));
                } else {
                    schedule.next = Instant::now() + schedule.config.interval();
                }
            }
        }
    }
    // Cancellation leaves unacknowledged IDs in SQLite for the next launch.
    requests.shutdown().await;
    while let Ok(first) = commands.try_recv() {
        persist(&mut store, first, &commands)?;
    }
    Ok(())
}
