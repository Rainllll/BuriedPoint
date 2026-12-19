use buried::{Client, Config, Result};

fn main() -> Result<()> {
    let mut config = Config::new("http://127.0.0.1:5678/events");
    config.app_name = "BuriedPoint example".into();
    config.user_id = "demo".into();
    config.custom_data = serde_json::json!({"source": "rust"});
    config.upload.interval_ms = 500;

    let client = Client::open("./data/rust-example", config)?;
    client.report("page_view", r#"{"page":"home"}"#, 1)?;
    client.report("checkout", "success", 10)?;
    client.flush()?;
    println!("两条事件已写入本地数据库。");

    // Let the demo run for one upload interval. A real app keeps its client
    // alive across calls. Close does not wait for a remote acknowledgement.
    std::thread::sleep(std::time::Duration::from_secs(1));
    client.close()
}
