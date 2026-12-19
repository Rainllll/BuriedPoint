use crate::event::{self, Event, Metadata};
use crate::{Config, Error, Result};
use aes::cipher::{block_padding::Pkcs7, BlockDecryptMut, BlockEncryptMut, KeyIvInit};
use rusqlite::{params, params_from_iter, Connection, OptionalExtension};
use std::fs::{self, File};
use std::path::{Path, PathBuf};
use std::sync::LazyLock;
use std::time::Duration;

// This codec is fixed by existing BuriedDb files and the C++ rollback path.
// The shared key is a format compatibility detail, not a device secret.
static LEGACY_KEY: LazyLock<[u8; 32]> = LazyLock::new(|| {
    let mut key = [0; 32];
    pbkdf2::pbkdf2_hmac::<sha2::Sha256>(b"buried_password", b"buried_salt", 1000, &mut key);
    key
});

fn encrypt(bytes: &[u8]) -> Vec<u8> {
    cbc::Encryptor::<aes::Aes256>::new((&*LEGACY_KEY).into(), &Default::default())
        .encrypt_padded_vec_mut::<Pkcs7>(bytes)
}

fn decode(bytes: &[u8]) -> Option<String> {
    let plain = cbc::Decryptor::<aes::Aes256>::new((&*LEGACY_KEY).into(), &Default::default())
        .decrypt_padded_vec_mut::<Pkcs7>(bytes)
        .ok()?;
    let text = String::from_utf8(plain).ok()?;
    if !text.trim_start().starts_with('{') {
        return None;
    }
    serde_json::from_str::<serde::de::IgnoredAny>(&text).ok()?;
    Some(text)
}

pub(crate) fn directory(work_dir: &Path) -> Result<PathBuf> {
    if work_dir.as_os_str().is_empty() {
        return Err(Error::Invalid("working directory"));
    }
    let dir = std::path::absolute(work_dir)?.join("buried");
    fs::create_dir_all(&dir)?;
    Ok(dir)
}

pub(crate) struct Batch {
    pub ids: Vec<i64>,
    pub body: Vec<u8>,
}

pub(crate) struct Store {
    db: Connection,
    metadata: Metadata,
    // Only one uploader may claim events in this work directory.
    _lock: File,
}

impl Store {
    pub(crate) fn open(dir: &Path, config: Config) -> Result<Self> {
        let lock = File::options()
            .create(true)
            .truncate(false)
            .write(true)
            .open(dir.join("uploader.lock"))?;
        fs2::FileExt::try_lock_exclusive(&lock)?;
        let db = Connection::open(dir.join("buried.db"))?;
        db.busy_timeout(Duration::from_secs(3))?;
        db.execute_batch(
            "
            PRAGMA journal_mode = WAL;
            PRAGMA synchronous = FULL;
            PRAGMA foreign_keys = ON;
            CREATE TABLE IF NOT EXISTS buried_data (
                id INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL,
                priority INTEGER NOT NULL,
                timestamp INTEGER NOT NULL,
                content BLOB NOT NULL
            );
            CREATE INDEX IF NOT EXISTS buried_priority ON buried_data(priority DESC, id ASC);
            CREATE TABLE IF NOT EXISTS buried_rejected (
                event_id INTEGER PRIMARY KEY REFERENCES buried_data(id) ON DELETE CASCADE,
                reason TEXT NOT NULL
            );
            CREATE TABLE IF NOT EXISTS buried_metadata (
                name TEXT PRIMARY KEY, value TEXT NOT NULL
            );
        ",
        )?;
        let saved = db
            .query_row(
                "SELECT value FROM buried_metadata WHERE name='device_id'",
                [],
                |row| row.get::<_, String>(0),
            )
            .optional()?;
        let device_id = match saved {
            Some(id) => id,
            None => {
                let id = event::legacy_device_id()
                    .filter(|s| !s.is_empty())
                    .unwrap_or_else(event::id);
                db.execute(
                    "INSERT INTO buried_metadata VALUES ('device_id', ?1)",
                    [&id],
                )?;
                id
            }
        };
        Ok(Self {
            db,
            metadata: Metadata::new(config, device_id),
            _lock: lock,
        })
    }

    pub(crate) fn write(&mut self, events: &[Event]) -> Result<()> {
        if events.is_empty() {
            return Ok(());
        }
        let tx = self.db.transaction()?;
        {
            let mut insert = tx.prepare_cached(
                "INSERT INTO buried_data (priority, timestamp, content) VALUES (?1, ?2, ?3)",
            )?;
            for event in events {
                let content = encrypt(&event.encode(&self.metadata)?);
                insert.execute(params![
                    event.priority,
                    event.created.timestamp_millis(),
                    content
                ])?;
            }
        }
        tx.commit()?;
        Ok(())
    }

    pub(crate) fn batch(&mut self, limit: u32) -> Result<Option<Batch>> {
        let mut ids = Vec::new();
        let mut records = Vec::new();
        let mut corrupt = Vec::new();
        {
            let mut query = self.db.prepare_cached(
                "SELECT id, content FROM buried_data
                 WHERE id NOT IN (SELECT event_id FROM buried_rejected)
                 ORDER BY priority DESC, id ASC LIMIT ?1",
            )?;
            let mut rows = query.query([limit])?;
            while let Some(row) = rows.next()? {
                let id = row.get(0)?;
                let record = row.get_ref(1)?.as_blob().ok().and_then(decode);
                if let Some(record) = record {
                    ids.push(id);
                    records.push(record);
                } else {
                    corrupt.push(id);
                }
            }
        }
        self.reject(&corrupt, "invalid cache record")?;
        if ids.is_empty() {
            return Ok(None);
        }
        // The original endpoint expects an array of JSON strings, not objects.
        Ok(Some(Batch {
            ids,
            body: serde_json::to_vec(&records)?,
        }))
    }

    pub(crate) fn acknowledge(&self, ids: &[i64]) -> Result<()> {
        let placeholders = vec!["?"; ids.len()].join(",");
        let sql = format!("DELETE FROM buried_data WHERE id IN ({placeholders})");
        self.db
            .prepare_cached(&sql)?
            .execute(params_from_iter(ids))?;
        Ok(())
    }

    pub(crate) fn reject(&mut self, ids: &[i64], reason: &str) -> Result<()> {
        if ids.is_empty() {
            return Ok(());
        }
        let tx = self.db.transaction()?;
        for id in ids {
            tx.execute(
                "INSERT OR IGNORE INTO buried_rejected(event_id, reason) VALUES (?1, ?2)",
                params![id, reason],
            )?;
        }
        tx.commit()?;
        Ok(())
    }
}
