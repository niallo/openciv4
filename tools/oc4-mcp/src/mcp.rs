use crate::tools::{call_tool, get_prompt, list_prompts, list_resources, list_tools, read_resource, AppState};
use anyhow::Result;
use axum::{
    extract::State,
    http::{HeaderMap, StatusCode},
    routing::post,
    Json, Router,
};
use serde_json::{json, Value};
use std::collections::HashSet;
use std::net::SocketAddr;
use std::sync::Arc;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::sync::Mutex;

const PROTOCOL_VERSION: &str = "2025-03-26";

pub struct McpDispatcher {
    state: AppState,
    subscribed_uris: Arc<Mutex<HashSet<String>>>,
}

impl McpDispatcher {
    pub fn new(state: AppState) -> Self {
        Self {
            state,
            subscribed_uris: Arc::new(Mutex::new(HashSet::new())),
        }
    }

    /// Handles a single JSON-RPC 2.0 request. Returns None for notifications.
    pub async fn handle(&self, req: Value) -> Option<Value> {
        let id = req.get("id").cloned();
        let method = req.get("method").and_then(|v| v.as_str()).unwrap_or("");
        let params = req.get("params").cloned().unwrap_or_else(|| json!({}));

        // Notifications have no id and expect no response
        if id.is_none() {
            return None;
        }
        let id_val = id.unwrap();

        let result: Result<Value> = match method {
            "initialize" => Ok(json!({
                "protocolVersion": PROTOCOL_VERSION,
                "capabilities": {
                    "tools": { "listChanged": false },
                    "resources": { "subscribe": true, "listChanged": false },
                    "prompts": { "listChanged": false }
                },
                "serverInfo": {
                    "name": "oc4-mcp",
                    "version": env!("CARGO_PKG_VERSION")
                },
                "instructions": "OpenCiv4 Code-Mode MCP assistant (5 tools). Start each turn with civ4_brief (RAM pre-fetched ~400-token digest). Use civ4_eval to run sandboxed JS against the fair-play 'civ' SDK for deep queries, cross-filtering, combat/path math, map annotations, or atomic order batches (mode='act' + expected_state_version). Use civ4_setup for status/list_binaries/configure (switch oc4core binary or default_mod)/options/validation/launching/saves, civ4_wait_turn to await AI turns, and civ4_plan for persistent strategy notes/reminders/mode."
            })),
            "ping" => Ok(json!({})),
            "tools/list" => Ok(json!({ "tools": list_tools() })),
            "tools/call" => {
                let name = params.get("name").and_then(|v| v.as_str()).unwrap_or("");
                let args = params
                    .get("arguments")
                    .cloned()
                    .unwrap_or_else(|| json!({}));
                match call_tool(&self.state, name, args).await {
                    Ok(v) => Ok(v),
                    Err(e) => Ok(json!({
                        "isError": true,
                        "content": [{ "type": "text", "text": format!("Error: {}", e) }]
                    })),
                }
            }
            "resources/list" => Ok(json!({ "resources": list_resources() })),
            "resources/read" => {
                let uri = params.get("uri").and_then(|v| v.as_str()).unwrap_or("");
                read_resource(&self.state, uri).await
            }
            "resources/subscribe" => {
                if let Some(uri) = params.get("uri").and_then(|v| v.as_str()) {
                    self.subscribed_uris.lock().await.insert(uri.to_string());
                }
                Ok(json!({}))
            }
            "resources/unsubscribe" => {
                if let Some(uri) = params.get("uri").and_then(|v| v.as_str()) {
                    self.subscribed_uris.lock().await.remove(uri);
                }
                Ok(json!({}))
            }
            "prompts/list" => Ok(json!({ "prompts": list_prompts() })),
            "prompts/get" => {
                let name = params.get("name").and_then(|v| v.as_str()).unwrap_or("");
                let args = params
                    .get("arguments")
                    .cloned()
                    .unwrap_or_else(|| json!({}));
                get_prompt(name, &args)
            }
            _ => {
                return Some(json!({
                    "jsonrpc": "2.0",
                    "id": id_val,
                    "error": { "code": -32601, "message": format!("Method not found: {}", method) }
                }));
            }
        };

        Some(match result {
            Ok(res) => json!({
                "jsonrpc": "2.0",
                "id": id_val,
                "result": res
            }),
            Err(e) => json!({
                "jsonrpc": "2.0",
                "id": id_val,
                "error": { "code": -32000, "message": e.to_string() }
            }),
        })
    }
}

/// Runs the MCP server over stdin/stdout (newline-delimited JSON-RPC 2.0, primary for Codex & Hermes).
pub async fn run_stdio(state: AppState) -> Result<()> {
    let dispatcher = Arc::new(McpDispatcher::new(state.clone()));
    let stdout = Arc::new(Mutex::new(tokio::io::stdout()));

    // Forward oc4core turn_started / phase_changed events to subscribed MCP resources
    let mut events_rx = state.bridge.subscribe();
    let subs = dispatcher.subscribed_uris.clone();
    let stdout_ev = stdout.clone();
    tokio::spawn(async move {
        while let Ok(ev) = events_rx.recv().await {
            let uri = match ev.event.as_str() {
                "turn_started" => "civ4://game/turn-brief",
                "phase_changed" => "civ4://session/status",
                _ => continue,
            };
            if subs.lock().await.contains(uri) {
                let notif = json!({
                    "jsonrpc": "2.0",
                    "method": "notifications/resources/updated",
                    "params": { "uri": uri }
                });
                if let Ok(line) = serde_json::to_string(&notif) {
                    let mut out = stdout_ev.lock().await;
                    let _ = out.write_all(format!("{}\n", line).as_bytes()).await;
                    let _ = out.flush().await;
                }
            }
        }
    });

    let stdin = tokio::io::stdin();
    let mut reader = BufReader::new(stdin);
    let mut line = String::new();

    loop {
        line.clear();
        let n = reader.read_line(&mut line).await?;
        if n == 0 {
            break;
        }
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let req: Value = match serde_json::from_str(trimmed) {
            Ok(v) => v,
            Err(e) => {
                let err = json!({
                    "jsonrpc": "2.0",
                    "id": Value::Null,
                    "error": { "code": -32700, "message": format!("Parse error: {}", e) }
                });
                let mut out = stdout.lock().await;
                out.write_all(format!("{}\n", serde_json::to_string(&err)?).as_bytes())
                    .await?;
                out.flush().await?;
                continue;
            }
        };

        if let Some(resp) = dispatcher.handle(req).await {
            let mut out = stdout.lock().await;
            out.write_all(format!("{}\n", serde_json::to_string(&resp)?).as_bytes())
                .await?;
            out.flush().await?;
        }
    }
    Ok(())
}

/// Runs the MCP server over Streamable HTTP (`POST /mcp` on localhost).
pub async fn run_http(state: AppState, addr: SocketAddr) -> Result<()> {
    let dispatcher = Arc::new(McpDispatcher::new(state));

    async fn handle_mcp(
        State(disp): State<Arc<McpDispatcher>>,
        _headers: HeaderMap,
        Json(payload): Json<Value>,
    ) -> (StatusCode, Json<Value>) {
        match disp.handle(payload).await {
            Some(resp) => (StatusCode::OK, Json(resp)),
            None => (StatusCode::ACCEPTED, Json(json!({}))),
        }
    }

    let app = Router::new()
        .route("/mcp", post(handle_mcp))
        .with_state(dispatcher);

    eprintln!("oc4-mcp listening on http://{}/mcp", addr);
    let listener = tokio::net::TcpListener::bind(addr).await?;
    axum::serve(listener, app).await?;
    Ok(())
}
