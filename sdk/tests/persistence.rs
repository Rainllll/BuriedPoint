use buried::{Client, Config, Error, UploadConfig};
use rusqlite::Connection;
use std::thread;
use tempfile::TempDir;

fn offline() -> Config {
    let mut config = Config::new("http://127.0.0.1:1/events");
    config.upload.interval_ms = 60_000;
    config
}

fn database(dir: &TempDir) -> Connection {
    Connection::open(dir.path().join("buried/buried.db")).unwrap()
}

fn count(db: &Connection) -> usize {
    db.query_row("SELECT count(*) FROM buried_data", [], |r| r.get(0))
        .unwrap()
}

#[test]
fn immediate_drop_drains_the_queue_and_releases_the_directory() {
    let dir = TempDir::new().unwrap();
    for iteration in 1..=5 {
        let sdk = Client::open(dir.path(), offline()).unwrap();
        for _ in 0..100 {
            sdk.report("退出前写入", "{}", 3).unwrap();
        }
        drop(sdk);
        assert_eq!(count(&database(&dir)), iteration * 100);
    }
}

#[test]
fn concurrent_producers_and_flush_are_durable() {
    let dir = TempDir::new().unwrap();
    let sdk = Client::open(dir.path(), offline()).unwrap();
    thread::scope(|scope| {
        for producer in 0..8 {
            let sdk = &sdk;
            scope.spawn(move || {
                for i in 0..200 {
                    sdk.report("concurrent", &format!("{producer}-{i}"), producer)
                        .unwrap();
                }
                sdk.flush().unwrap();
            });
        }
    });
    let db = database(&dir);
    assert_eq!(count(&db), 1600);
    let unique: i64 = db
        .query_row(
            "SELECT count(DISTINCT content) FROM buried_data",
            [],
            |row| row.get(0),
        )
        .unwrap();
    assert_eq!(unique, 1600);
    sdk.close().unwrap();
}

#[test]
fn config_update_is_atomic_and_validated() {
    let dir = TempDir::new().unwrap();
    let sdk = Client::open(dir.path(), offline()).unwrap();
    sdk.set_upload_config(10, 3000).unwrap();
    sdk.set_upload_config(0, 0).unwrap();
    sdk.set_upload_config(30, 0).unwrap();
    assert!(sdk.set_upload_config(15, 99).is_err());
    assert!(sdk.set_upload_config(101, 5000).is_err());
    assert!(sdk.set_upload_config(10, 60001).is_err());
    assert_eq!(
        sdk.upload_config(),
        UploadConfig {
            batch_size: 30,
            interval_ms: 3000
        }
    );
    thread::scope(|scope| {
        for (batch, interval) in [(30, 3000), (40, 4000), (50, 5000)] {
            let sdk = &sdk;
            scope.spawn(move || {
                for _ in 0..1000 {
                    sdk.set_upload_config(batch, interval).unwrap();
                    let actual = sdk.upload_config();
                    assert_eq!(actual.batch_size * 100, actual.interval_ms);
                }
            });
        }
    });
}

#[test]
fn startup_rejects_bad_config_and_duplicate_uploaders() {
    let dir = TempDir::new().unwrap();
    for url in [
        "",
        "ftp://example.org",
        "http://user:pass@localhost/",
        "http://localhost:0",
    ] {
        assert!(matches!(
            Client::open(dir.path(), Config::new(url)),
            Err(Error::Invalid(_))
        ));
    }
    let mut config = offline();
    config.upload.batch_size = 0;
    assert!(matches!(
        Client::open(dir.path(), config),
        Err(Error::Invalid(_))
    ));
    let sdk = Client::open(dir.path(), offline()).unwrap();
    assert!(Client::open(dir.path(), offline()).is_err());
    sdk.close().unwrap();
    Client::open(dir.path(), offline())
        .unwrap()
        .close()
        .unwrap();
}

#[test]
fn full_queue_returns_backpressure_and_keeps_every_accepted_event() {
    let dir = TempDir::new().unwrap();
    let sdk = Client::open(dir.path(), offline()).unwrap();
    let db = database(&dir);
    db.execute_batch("BEGIN IMMEDIATE").unwrap();
    // Hold the write lock to fill the bounded channel without relying on timing.
    let mut accepted = 0;
    for _ in 0..5000 {
        match sdk.report("event", "{}", 1) {
            Ok(()) => accepted += 1,
            Err(Error::QueueFull) => break,
            Err(e) => panic!("unexpected error: {e}"),
        }
    }
    assert!((4096..5000).contains(&accepted));
    db.execute_batch("COMMIT").unwrap();
    sdk.flush().unwrap();
    assert_eq!(count(&db), accepted);
}

#[test]
fn write_errors_reach_flush_and_close() {
    let dir = TempDir::new().unwrap();
    let sdk = Client::open(dir.path(), offline()).unwrap();
    let db = database(&dir);
    db.execute_batch(
        "CREATE TRIGGER refuse BEFORE INSERT ON buried_data
                      BEGIN SELECT RAISE(ABORT, 'test failure'); END;",
    )
    .unwrap();
    sdk.report("write", "{}", 1).unwrap();
    assert!(sdk.flush().is_err());
    assert!(matches!(sdk.close(), Err(Error::Database(_))));
    assert_eq!(count(&db), 0);
}
