use buried::{Client, Config};
use rusqlite::Connection;
use serde_json::{json, Value};
use std::time::{Duration, Instant};
use tempfile::TempDir;
use tiny_http::{Method, Request, Response, Server};

const DEADLINE: Duration = Duration::from_secs(5);

struct Fixture {
    dir: TempDir,
    server: Server,
}

impl Fixture {
    fn new() -> Self {
        Self {
            dir: TempDir::new().unwrap(),
            server: Server::http("127.0.0.1:0").unwrap(),
        }
    }

    fn start(&self) -> Client {
        let mut config = Config::new(format!("http://{}/events", self.server.server_addr()));
        config.app_name = "应用".into();
        config.user_id = "test".into();
        config.custom_data = json!({"client": "rust"});
        config.upload.interval_ms = 60_000;
        Client::open(self.dir.path(), config).unwrap()
    }

    fn db(&self) -> Connection {
        Connection::open(self.dir.path().join("buried/buried.db")).unwrap()
    }

    fn request(&self) -> (Request, Vec<Value>) {
        let mut request = self
            .server
            .recv_timeout(DEADLINE)
            .unwrap()
            .expect("expected POST");
        assert_eq!(request.method(), &Method::Post);
        assert_eq!(request.url(), "/events");
        let records: Vec<String> = serde_json::from_reader(request.as_reader()).unwrap();
        let values = records
            .into_iter()
            .map(|r| serde_json::from_str(&r).unwrap())
            .collect();
        (request, values)
    }

    fn pending(&self) -> usize {
        self.db()
            .query_row("SELECT count(*) FROM buried_data", [], |row| row.get(0))
            .unwrap()
    }

    fn wait_pending(&self, expected: usize) {
        let deadline = Instant::now() + DEADLINE;
        while self.pending() != expected {
            assert!(
                Instant::now() < deadline,
                "expected {expected} rows, got {}",
                self.pending()
            );
            std::thread::sleep(Duration::from_millis(10));
        }
    }
}

fn respond(request: Request, status: u16, body: &str) {
    request
        .respond(Response::from_string(body).with_status_code(status))
        .unwrap()
}

#[test]
fn priority_fifo_payload_and_strict_ack() {
    let f = Fixture::new();
    let sdk = f.start();
    for (title, priority) in [("low", 1), ("第一", 9), ("second", 9)] {
        sdk.report(title, r#"{"item":"x"}"#, priority).unwrap();
    }
    sdk.flush().unwrap();
    sdk.set_upload_config(2, 100).unwrap();
    let (first, batch) = f.request();
    assert_eq!(batch.len(), 2);
    assert_eq!(batch[0]["title"], "第一");
    assert_eq!(batch[1]["title"], "second");
    assert_eq!(batch[0]["app_name"], "应用");
    assert_eq!(batch[0]["data"], r#"{"item":"x"}"#);
    assert_eq!(batch[0]["custom_data"], json!({"client":"rust"}));
    assert_ne!(batch[0]["report_id"], batch[1]["report_id"]);
    assert_eq!(batch[0]["lifecycle_id"], batch[1]["lifecycle_id"]);
    assert!(!batch[0]["device_id"].as_str().unwrap().is_empty());
    respond(first, 200, r#"{"code":42}"#);
    let (retry, same) = f.request();
    assert_eq!(same, batch);
    assert_eq!(f.pending(), 3);
    respond(retry, 200, r#"{"code":0}"#);
    let (last, remaining) = f.request();
    assert_eq!(remaining.len(), 1);
    assert_eq!(remaining[0]["title"], "low");
    respond(last, 200, r#"{"code":0}"#);
    f.wait_pending(0);
}

#[test]
fn payload_too_large_is_split_and_bad_row_does_not_block_the_rest() {
    let f = Fixture::new();
    let sdk = f.start();
    sdk.report("oversized", "big", 2).unwrap();
    sdk.report("normal", "small", 1).unwrap();
    sdk.flush().unwrap();
    sdk.set_upload_config(10, 100).unwrap();
    let (all, records) = f.request();
    assert_eq!(records.len(), 2);
    respond(all, 413, "");
    let (one, records) = f.request();
    assert_eq!(records.len(), 1);
    assert_eq!(records[0]["title"], "oversized");
    respond(one, 413, "");
    let (another, records) = f.request();
    assert_eq!(records.len(), 1);
    assert_eq!(records[0]["title"], "normal");
    respond(another, 200, r#"{"code":0}"#);
    f.wait_pending(1);
    let reason: String = f
        .db()
        .query_row("SELECT reason FROM buried_rejected", [], |row| row.get(0))
        .unwrap();
    assert_eq!(reason, "HTTP 413");
}

#[test]
fn slow_http_does_not_block_flush_or_shutdown_and_unacked_rows_resume() {
    let f = Fixture::new();
    let sdk = f.start();
    sdk.report("first", "one", 1).unwrap();
    sdk.flush().unwrap();
    sdk.set_upload_config(1, 100).unwrap();
    let (stalled, awaiting) = f.request();
    sdk.report("next", "two", 2).unwrap();
    let start = Instant::now();
    sdk.flush().unwrap();
    sdk.close().unwrap();
    assert!(start.elapsed() < DEADLINE);
    assert_eq!(f.pending(), 2);
    drop(stalled);
    let reopened = f.start();
    reopened.set_upload_config(10, 100).unwrap();
    let (resumed, records) = f.request();
    assert_eq!(records.len(), 2);
    assert_eq!(records[1], awaiting[0]);
    assert_eq!(records[0]["device_id"], records[1]["device_id"]);
    respond(resumed, 200, r#"{"code":0}"#);
    f.wait_pending(0);
}

#[test]
fn cpp_cache_and_corrupt_row_can_coexist() {
    let f = Fixture::new();
    f.start().close().unwrap();
    // Generated by the original C++ BuriedDb / AESCrypt using a synthetic event.
    f.db().execute_batch("
        INSERT INTO buried_data(priority, timestamp, content) VALUES
        (10, 41, X'00'),
        (7, 42, X'B98C533557A3B8455671EDD389A7482F28D4E2C21097EA27B6B484A0F2E95592BE3F7F5A71910A526B2EBC623008735039C849B293FC71753177A12ACA504FAB');
    ").unwrap();
    let sdk = f.start();
    sdk.set_upload_config(10, 100).unwrap();
    let (req, batch) = f.request();
    assert_eq!(
        batch,
        [json!({"title":"legacy","data":"{}","priority":7,"report_id":"old-1"})]
    );
    respond(req, 200, r#"{"code":0}"#);
    f.wait_pending(1);
    assert_eq!(
        f.db()
            .query_row("SELECT count(*) FROM buried_rejected", [], |row| row
                .get::<_, u32>(0))
            .unwrap(),
        1
    );
}

#[test]
fn http_error_and_missing_receipt_cannot_delete_events() {
    let f = Fixture::new();
    let sdk = f.start();
    sdk.report("kept", "", 1).unwrap();
    sdk.flush().unwrap();
    sdk.set_upload_config(1, 100).unwrap();
    let (first, batch) = f.request();
    respond(first, 503, r#"{"code":0}"#);
    let (retry, same) = f.request();
    assert_eq!(same, batch);
    respond(retry, 200, "<html>not an acknowledgement</html>");
    let (last, same) = f.request();
    assert_eq!(same, batch);
    assert_eq!(f.pending(), 1);
    respond(last, 200, r#"{"code":0}"#);
    f.wait_pending(0);
}

#[test]
fn retry_reselects_priorities_and_acks_only_the_inflight_ids() {
    let f = Fixture::new();
    let sdk = f.start();
    sdk.report("first", "", 1).unwrap();
    sdk.flush().unwrap();
    sdk.set_upload_config(1, 100).unwrap();
    let (failed, old) = f.request();
    respond(failed, 503, "");
    sdk.report("urgent", "", u32::MAX).unwrap();
    sdk.flush().unwrap();
    let (urgent, batch) = f.request();
    assert_eq!(batch.len(), 1);
    assert_eq!(batch[0]["title"], "urgent");
    sdk.report("middle", "", 5).unwrap();
    sdk.flush().unwrap();
    respond(urgent, 200, r#"{"code":0}"#);
    let (middle, batch) = f.request();
    assert_eq!(batch[0]["title"], "middle");
    assert_eq!(f.pending(), 2);
    respond(middle, 200, r#"{"code":0}"#);
    let (last, remaining) = f.request();
    assert_eq!(remaining, old);
    respond(last, 200, r#"{"code":0}"#);
    f.wait_pending(0);
}
