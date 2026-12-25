use crate::discovery::{binary_supports_control_bridge, running_binary_for_pid, RuntimeConfig};
use anyhow::{anyhow, Context, Result};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::HashMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, RwLock};
use std::time::Duration;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::TcpStream;
use tokio::process::Command;
use tokio::sync::{broadcast, oneshot, Mutex};

#[derive(Debug, Clone, Deserialize, Serialize)]
pub struct DiscoveryInfo {
    pub pid: u64,
    pub port: u16,
    pub token: String,
    #[serde(default)]
    pub mod_folder: String,
    #[serde(default)]
    pub mode: String,
}

#[derive(Debug, Clone)]
pub struct BridgeEvent {
    pub event: String,
    #[allow(dead_code)]
    pub params: Value,
}

struct ActiveConn {
    pid: u64,
    port: u16,
    writer: Arc<Mutex<tokio::net::tcp::OwnedWriteHalf>>,
    pending: Arc<Mutex<HashMap<u64, oneshot::Sender<Result<Value>>>>>,
    reader_task: tokio::task::JoinHandle<()>,
}

impl ActiveConn {
    fn is_alive(&self) -> bool {
        !self.reader_task.is_finished()
    }
}

#[derive(Clone)]
pub struct BridgeClient {
    config: Arc<RwLock<RuntimeConfig>>,
    conn: Arc<Mutex<Option<ActiveConn>>>,
    next_id: Arc<AtomicU64>,
    events_tx: broadcast::Sender<BridgeEvent>,
}

impl BridgeClient {
    pub fn new(config: Arc<RwLock<RuntimeConfig>>) -> Self {
        let (events_tx, _) = broadcast::channel(64);
        Self {
            config,
            conn: Arc::new(Mutex::new(None)),
            next_id: Arc::new(AtomicU64::new(1)),
            events_tx,
        }
    }

    pub fn subscribe(&self) -> broadcast::Receiver<BridgeEvent> {
        self.events_tx.subscribe()
    }

    pub fn read_discovery(&self) -> Option<DiscoveryInfo> {
        let ctrl_path = self.config.read().unwrap().control_json_path();
        let txt = fs::read_to_string(ctrl_path).ok()?;
        let val: Value = serde_json::from_str(&txt).ok()?;
        let pid = val.get("pid")?.as_u64()?;
        if !is_pid_alive(pid) {
            return None;
        }
        Some(DiscoveryInfo {
            pid,
            port: val.get("port")?.as_u64()? as u16,
            token: val.get("token")?.as_str()?.to_string(),
            mod_folder: val
                .get("mod")
                .and_then(|v| v.as_str())
                .unwrap_or("")
                .to_string(),
            mode: val
                .get("mode")
                .and_then(|v| v.as_str())
                .unwrap_or("")
                .to_string(),
        })
    }

    async fn connect_from_discovery(&self) -> Result<ActiveConn> {
        let info = self
            .read_discovery()
            .ok_or_else(|| anyhow!("no running oc4core found (missing control.json)"))?;
        self.connect_direct(info.pid, info.port, &info.token).await
    }

    async fn connect_direct(&self, pid: u64, port: u16, token: &str) -> Result<ActiveConn> {
        let stream = TcpStream::connect(("127.0.0.1", port))
            .await
            .with_context(|| format!("failed to connect to oc4core on 127.0.0.1:{}", port))?;
        let _ = stream.set_nodelay(true);
        let (read_half, write_half) = stream.into_split();
        let writer = Arc::new(Mutex::new(write_half));
        let pending: Arc<Mutex<HashMap<u64, oneshot::Sender<Result<Value>>>>> =
            Arc::new(Mutex::new(HashMap::new()));

        let pending_bg = pending.clone();
        let events_tx = self.events_tx.clone();
        let reader_task = tokio::spawn(async move {
            let mut reader = BufReader::new(read_half);
            let mut line = String::new();
            loop {
                line.clear();
                match reader.read_line(&mut line).await {
                    Ok(0) | Err(_) => break,
                    Ok(_) => {
                        let trimmed = line.trim();
                        if trimmed.is_empty() {
                            continue;
                        }
                        if let Ok(val) = serde_json::from_str::<Value>(trimmed) {
                            if let Some(ev) = val.get("event").and_then(|v| v.as_str()) {
                                let _ = events_tx.send(BridgeEvent {
                                    event: ev.to_string(),
                                    params: val.get("params").cloned().unwrap_or(Value::Null),
                                });
                                continue;
                            }
                            if let Some(id) = val.get("id").and_then(|v| v.as_u64()) {
                                if let Some(tx) = pending_bg.lock().await.remove(&id) {
                                    if let Some(err) = val.get("error") {
                                        let code = err
                                            .get("code")
                                            .and_then(|v| v.as_str())
                                            .unwrap_or("RPC_ERROR");
                                        let msg = err
                                            .get("message")
                                            .and_then(|v| v.as_str())
                                            .unwrap_or("unknown error");
                                        let _ = tx.send(Err(anyhow!("{}: {}", code, msg)));
                                    } else {
                                        let _ = tx.send(Ok(
                                            val.get("result").cloned().unwrap_or(Value::Null)
                                        ));
                                    }
                                }
                            }
                        }
                    }
                }
            }
            // Fail any remaining waiters
            let mut map = pending_bg.lock().await;
            for (_, tx) in map.drain() {
                let _ = tx.send(Err(anyhow!("oc4core connection closed")));
            }
        });

        let conn = ActiveConn {
            pid,
            port,
            writer,
            pending,
            reader_task,
        };

        // Authenticate immediately
        let auth_res = self
            .send_on(&conn, "auth", json!({ "token": token }), Duration::from_secs(5))
            .await?;
        if auth_res.get("ok").and_then(|v| v.as_bool()) != Some(true) {
            conn.reader_task.abort();
            return Err(anyhow!("oc4core rejected auth token"));
        }
        Ok(conn)
    }

    async fn send_on(
        &self,
        conn: &ActiveConn,
        method: &str,
        params: Value,
        timeout: Duration,
    ) -> Result<Value> {
        let id = self.next_id.fetch_add(1, Ordering::Relaxed);
        let (tx, rx) = oneshot::channel();
        conn.pending.lock().await.insert(id, tx);

        let line = format!(
            "{}\n",
            serde_json::to_string(&json!({"id": id, "method": method, "params": params}))?
        );
        {
            let mut w = conn.writer.lock().await;
            if let Err(e) = w.write_all(line.as_bytes()).await {
                conn.pending.lock().await.remove(&id);
                return Err(anyhow!("write to oc4core failed: {}", e));
            }
        }

        match tokio::time::timeout(timeout, rx).await {
            Ok(Ok(res)) => res,
            Ok(Err(_)) => Err(anyhow!("oc4core dropped request")),
            Err(_) => {
                conn.pending.lock().await.remove(&id);
                Err(anyhow!("timeout waiting for oc4core method '{}'", method))
            }
        }
    }

    async fn ensure_connected(&self) -> Result<()> {
        let mut guard = self.conn.lock().await;
        if let Some(ref c) = *guard {
            if c.is_alive() {
                // Check if discovery switched to a newer relaunched PID/port
                if let Some(disc) = self.read_discovery() {
                    if disc.pid == c.pid && disc.port == c.port {
                        return Ok(());
                    }
                    // Relaunched! Reconnect to the new process
                    c.reader_task.abort();
                    *guard = None;
                } else {
                    return Ok(());
                }
            } else {
                *guard = None;
            }
        }
        let fresh = self.connect_from_discovery().await?;
        *guard = Some(fresh);
        Ok(())
    }

    pub async fn call(&self, method: &str, params: Value) -> Result<Value> {
        self.call_timeout(method, params, Duration::from_secs(20))
            .await
    }

    pub async fn call_timeout(
        &self,
        method: &str,
        params: Value,
        timeout: Duration,
    ) -> Result<Value> {
        for attempt in 0..2 {
            self.ensure_connected().await?;
            let guard = self.conn.lock().await;
            let Some(ref c) = *guard else {
                return Err(anyhow!("not connected to oc4core"));
            };
            let res = self.send_on(c, method, params.clone(), timeout).await;
            drop(guard);
            match res {
                Ok(v) => return Ok(v),
                Err(e) if attempt == 0 && e.to_string().contains("closed") => {
                    *self.conn.lock().await = None;
                    tokio::time::sleep(Duration::from_millis(200)).await;
                }
                Err(e) => return Err(e),
            }
        }
        Err(anyhow!("bridge call '{}' failed", method))
    }

    pub async fn try_status(&self) -> Value {
        match self
            .call_timeout("session.status", json!({}), Duration::from_secs(2))
            .await
        {
            Ok(v) => v,
            Err(_) => json!({
                "running": false,
                "phase": "offline",
            }),
        }
    }

    pub fn running_binary(&self) -> Option<PathBuf> {
        let disc = self.read_discovery()?;
        running_binary_for_pid(disc.pid)
    }

    /// Launches a fresh oc4core instance (either new game JSON or load save) and waits for it to be ready.
    pub async fn launch_oc4core(
        &self,
        mod_name: Option<&str>,
        oc4core_override: Option<&Path>,
        new_game_json: Option<&Path>,
        load_save: Option<&Path>,
        headless: bool,
    ) -> Result<Value> {
        let cfg = self.config.read().unwrap().clone();

        let oc4core = oc4core_override
            .map(|p| p.to_path_buf())
            .or_else(|| cfg.resolve_oc4core(mod_name))
            .ok_or_else(|| anyhow!("oc4core binary not found; configure it with civ4_setup(action='configure') or pass --oc4core"))?;
        if !binary_supports_control_bridge(&oc4core) {
            return Err(anyhow!(
                "selected oc4core binary '{}' was built without MCP ControlServer (--control-port) support and cannot connect to oc4-mcp; run civ4_setup(action='list_binaries') to pick a compatible build",
                oc4core.display()
            ));
        }
        let civ4 = cfg
            .resolve_civ4()
            .ok_or_else(|| anyhow!("Civ4 Beyond the Sword folder not found; configure it with civ4_setup(action='configure') or pass --civ4"))?;

        // Quit any existing instance cleanly so we don't have two competing windows
        let prev_pid = self.read_discovery().map(|d| d.pid);
        if prev_pid.is_some() {
            let _ = self
                .call_timeout("session.quit", json!({}), Duration::from_secs(2))
                .await;
            *self.conn.lock().await = None;
            tokio::time::sleep(Duration::from_millis(350)).await;
        }

        let mut cmd = Command::new(&oc4core);
        cmd.env("OC4_DOCUMENTS", &cfg.documents_dir);
        cmd.arg("--civ4").arg(&civ4);
        if let Some(m) = mod_name.filter(|s| !s.is_empty()) {
            cmd.arg("--mod").arg(m);
        }
        if headless {
            cmd.arg("--headless-play");
        } else {
            cmd.arg("--play");
        }
        if let Some(cfg_path) = new_game_json {
            cmd.arg("--new-game-json").arg(cfg_path);
        }
        if let Some(save_path) = load_save {
            cmd.arg("--load").arg(save_path);
        }
        cmd.stdin(std::process::Stdio::null());
        let log_path = cfg.mcp_dir().join("last_launch.log");
        let _ = fs::create_dir_all(cfg.mcp_dir());
        if let Ok(log_file) = fs::File::create(&log_path) {
            if let Ok(log_err) = log_file.try_clone() {
                cmd.stdout(std::process::Stdio::from(log_file));
                cmd.stderr(std::process::Stdio::from(log_err));
            } else {
                cmd.stdout(std::process::Stdio::null());
                cmd.stderr(std::process::Stdio::null());
            }
        } else {
            cmd.stdout(std::process::Stdio::null());
            cmd.stderr(std::process::Stdio::null());
        }

        // Detach oc4core into its own session so restarting/closing a stdio MCP client
        // never kills the player's live game window.
        #[cfg(unix)]
        unsafe {
            cmd.pre_exec(|| {
                if libc::setsid() == -1 {
                    return Err(std::io::Error::last_os_error());
                }
                Ok(())
            });
        }

        let mut child = cmd
            .spawn()
            .with_context(|| format!("failed to launch {}", oc4core.display()))?;
        let mut expected_pid = child.id().map(|id| id as u64);
        let mut handoff_deadline: Option<tokio::time::Instant> = None;

        // Wait for control.json with the new PID and human_turn phase
        let deadline = tokio::time::Instant::now() + Duration::from_secs(45);
        loop {
            if expected_pid.is_some() {
                if let Ok(Some(status)) = child.try_wait() {
                    if status.success() {
                        // Exit 0 before control.json means oc4core likely handed off to
                        // another mod process (e.g. Windows CreateProcessW or non-exec relaunch).
                        // Stop pinning to the parent PID and wait for the relaunched instance.
                        expected_pid = None;
                        handoff_deadline = Some(
                            (tokio::time::Instant::now() + Duration::from_secs(15)).min(deadline),
                        );
                    } else {
                        let tail = read_log_tail(&log_path, 15);
                        return Err(format_early_exit(status, &log_path, &tail));
                    }
                }
            }
            let now = tokio::time::Instant::now();
            if let Some(hd) = handoff_deadline {
                if now > hd {
                    let tail = read_log_tail(&log_path, 15);
                    let detail = if tail.is_empty() {
                        " (empty log)".to_string()
                    } else {
                        format!(":\n{}", tail)
                    };
                    return Err(anyhow!(
                        "oc4core exited with status 0 without starting a control bridge — log ({}){}",
                        log_path.display(),
                        detail
                    ));
                }
            }
            if now > deadline {
                return Err(anyhow!(
                    "timed out waiting for launched oc4core (pid {:?}) to become ready (see {})",
                    expected_pid,
                    log_path.display()
                ));
            }
            if let Some(disc) = self.read_discovery() {
                let is_new = expected_pid.map(|p| p == disc.pid).unwrap_or(true)
                    && prev_pid.map(|p| p != disc.pid).unwrap_or(true);
                if is_new {
                    // Relaunched process registered its control bridge; let the full deadline apply.
                    handoff_deadline = None;
                    if let Ok(st) = self
                        .call_timeout("session.status", json!({}), Duration::from_secs(2))
                        .await
                    {
                        let phase = st.get("phase").and_then(|v| v.as_str()).unwrap_or("");
                        if phase == "human_turn" || phase == "game_over" {
                            return Ok(st);
                        }
                    }
                }
            }
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
    }

    pub async fn wait_for_relaunch(&self, prev_pid: Option<u64>, timeout: Duration) -> Result<Value> {
        *self.conn.lock().await = None;
        let deadline = tokio::time::Instant::now() + timeout;
        loop {
            if tokio::time::Instant::now() > deadline {
                return Err(anyhow!("timed out waiting for oc4core relaunch"));
            }
            if let Some(disc) = self.read_discovery() {
                if prev_pid.map(|p| p != disc.pid).unwrap_or(true) {
                    if let Ok(st) = self
                        .call_timeout("session.status", json!({}), Duration::from_secs(2))
                        .await
                    {
                        let phase = st.get("phase").and_then(|v| v.as_str()).unwrap_or("");
                        if phase == "human_turn" || phase == "game_over" {
                            return Ok(st);
                        }
                    }
                }
            }
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
    }

    pub async fn wait_for_human_turn(&self, min_turn: Option<i64>, timeout: Duration) -> Result<Value> {
        let mut rx = self.subscribe();
        let deadline = tokio::time::Instant::now() + timeout;
        loop {
            let st = self
                .call_timeout("session.status", json!({}), Duration::from_secs(3))
                .await?;
            let phase = st.get("phase").and_then(|v| v.as_str()).unwrap_or("");
            let turn = st.get("turn").and_then(|v| v.as_i64()).unwrap_or(-1);
            let diplo_interrupt = st
                .get("waiting_on")
                .and_then(|v| v.as_array())
                .map(|a| a.iter().any(|x| x.as_str() == Some("diplomacy")))
                .unwrap_or(false);
            let turn_ok = min_turn.map(|mt| turn >= mt).unwrap_or(true);
            if (phase == "human_turn" && turn_ok) || phase == "game_over" || (phase == "ai_turn" && diplo_interrupt) {
                return Ok(st);
            }
            let rem = deadline.saturating_duration_since(tokio::time::Instant::now());
            if rem.is_zero() {
                return Ok(st);
            }
            let wait = rem.min(Duration::from_millis(250));
            let _ = tokio::time::timeout(wait, rx.recv()).await;
        }
    }
}

fn read_log_tail(log_path: &Path, max_lines: usize) -> String {
    fs::read_to_string(log_path)
        .unwrap_or_default()
        .lines()
        .rev()
        .take(max_lines)
        .collect::<Vec<_>>()
        .into_iter()
        .rev()
        .collect::<Vec<_>>()
        .join("\n")
        .trim()
        .to_string()
}

fn format_early_exit(
    status: std::process::ExitStatus,
    log_path: &Path,
    tail: &str,
) -> anyhow::Error {
    if tail.is_empty() {
        anyhow!(
            "oc4core exited early ({}) — log ({}) (empty)",
            status,
            log_path.display()
        )
    } else {
        anyhow!(
            "oc4core exited early ({}) — log ({}):\n{}",
            status,
            log_path.display(),
            tail
        )
    }
}

fn is_pid_alive(pid: u64) -> bool {
    if pid == 0 {
        return false;
    }
    #[cfg(unix)]
    unsafe {
        let rc = libc::kill(pid as libc::pid_t, 0);
        if rc == 0 {
            return true;
        }
        let err = std::io::Error::last_os_error().raw_os_error().unwrap_or(0);
        err == libc::EPERM
    }
    #[cfg(not(unix))]
    {
        let _ = pid;
        true
    }
}
