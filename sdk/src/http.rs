use crate::storage::Batch;
use crate::Result;
use reqwest::{redirect, Client, Url};
use serde::Deserialize;
use std::time::Duration;

#[derive(Clone)]
pub(crate) struct Uploader {
    client: Client,
    endpoint: Url,
}

#[derive(Debug, PartialEq, Eq)]
pub(crate) enum Outcome {
    Acknowledged,
    Split(u16),
    Retry,
}

impl Uploader {
    pub(crate) fn new(endpoint: Url) -> Result<Self> {
        let client = Client::builder()
            .redirect(redirect::Policy::none())
            .connect_timeout(Duration::from_secs(3))
            .timeout(Duration::from_secs(10))
            .build()?;
        Ok(Self { client, endpoint })
    }

    pub(crate) async fn upload(self, batch: Batch) -> (Vec<i64>, Outcome) {
        let result = self.post(batch.body).await.unwrap_or(Outcome::Retry);
        (batch.ids, result)
    }

    async fn post(&self, body: Vec<u8>) -> reqwest::Result<Outcome> {
        let mut response = self
            .client
            .post(self.endpoint.clone())
            .header(reqwest::header::CONTENT_TYPE, "application/json")
            .body(body)
            .send()
            .await?;
        let status = response.status();
        if matches!(status.as_u16(), 413 | 422) {
            return Ok(Outcome::Split(status.as_u16()));
        }
        if !status.is_success() {
            return Ok(Outcome::Retry);
        }

        #[derive(Deserialize)]
        struct Receipt {
            code: i64,
        }

        let mut payload = Vec::new();
        while let Some(chunk) = response.chunk().await? {
            if payload.len() + chunk.len() > 64 * 1024 {
                return Ok(Outcome::Retry);
            }
            payload.extend_from_slice(&chunk);
        }
        Ok(match serde_json::from_slice(&payload) {
            Ok(Receipt { code: 0 }) => Outcome::Acknowledged,
            _ => Outcome::Retry,
        })
    }
}
