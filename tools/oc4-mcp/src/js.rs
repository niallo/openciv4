use crate::format::{format_empire_summary_tsv, format_map_text};
use crate::tools::{AgentMode, AppState};
use anyhow::{anyhow, Result};
use rquickjs::{Context, Function, Runtime};
use serde_json::{json, Value};
use std::collections::HashMap;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const MAX_MEMORY_BYTES: usize = 16 * 1024 * 1024; // 16 MiB
const MAX_STACK_BYTES: usize = 512 * 1024; // 512 KiB
const MAX_EXEC_MS: u64 = 3_000; // wall clock cap including RPCs (pure JS loops capped by step check)
const MAX_PURE_JS_MS: u64 = 150; // pure CPU budget outside host RPCs

#[derive(Debug, Clone)]
pub struct EvalOutcome {
    pub value: Value,
    pub logs: Vec<String>,
    pub annotations: Vec<Value>,
    pub camera_focus: Option<Value>,
    pub queued_orders: Vec<Value>,
}

/// Runs sandboxed ES2020 JavaScript in QuickJS against the fair-play `civ` API.
///
/// - Zero filesystem, network, process, or timer globals.
/// - Hard 16 MiB memory cap, 512 KiB stack cap, and CPU interrupt handler.
/// - Host RPC calls run on the Tokio runtime via `Handle::block_on` from a blocking worker thread,
///   with per-call memoization within the script execution so repeated reads cost ~0 ms.
/// - Annotations, camera focus, and game orders are buffered and only returned if the script
///   completes cleanly without throwing.
pub async fn run_civ4_eval(
    state: AppState,
    code: String,
    allow_orders: bool,
    dry_run: bool,
) -> Result<EvalOutcome> {
    let handle = tokio::runtime::Handle::current();
    tokio::task::spawn_blocking(move || run_blocking(handle, state, code, allow_orders, dry_run))
        .await
        .map_err(|e| anyhow!("eval worker panicked: {}", e))?
}

fn run_blocking(
    handle: tokio::runtime::Handle,
    state: AppState,
    code: String,
    allow_orders: bool,
    dry_run: bool,
) -> Result<EvalOutcome> {
    let rt = Runtime::new().map_err(|e| anyhow!("QuickJS init failed: {}", e))?;
    rt.set_memory_limit(MAX_MEMORY_BYTES);
    rt.set_max_stack_size(MAX_STACK_BYTES);

    let start_wall = Instant::now();
    let rpc_time_ms = Arc::new(Mutex::new(0u64));
    let rpc_time_for_guard = rpc_time_ms.clone();

    rt.set_interrupt_handler(Some(Box::new(move || {
        let wall_ms = start_wall.elapsed().as_millis() as u64;
        if wall_ms > MAX_EXEC_MS {
            return true;
        }
        let spent_rpc = *rpc_time_for_guard.lock().unwrap();
        let js_cpu_ms = wall_ms.saturating_sub(spent_rpc);
        js_cpu_ms > MAX_PURE_JS_MS
    })));

    let ctx = Context::full(&rt).map_err(|e| anyhow!("QuickJS context failed: {}", e))?;

    let logs: Arc<Mutex<Vec<String>>> = Arc::new(Mutex::new(Vec::new()));
    let annotations: Arc<Mutex<Vec<Value>>> = Arc::new(Mutex::new(Vec::new()));
    let camera_focus: Arc<Mutex<Option<Value>>> = Arc::new(Mutex::new(None));
    let queued_orders: Arc<Mutex<Vec<Value>>> = Arc::new(Mutex::new(Vec::new()));
    let rpc_memo: Arc<Mutex<HashMap<String, String>>> = Arc::new(Mutex::new(HashMap::new()));

    let result_json: Result<String> = ctx.with(|ctx| {
        let globals = ctx.globals();

        // Low-level RPC bridge function `__rpc(method, paramsJson) -> resultJson`
        let h_rpc = handle.clone();
        let st_rpc = state.clone();
        let memo_rpc = rpc_memo.clone();
        let rpc_timer = rpc_time_ms.clone();
        let rpc_fn = Function::new(ctx.clone(), move |method: String, params_json: String| -> rquickjs::Result<String> {
            let t0 = Instant::now();
            let cache_key = format!("{}::{}", method, params_json);
            if let Some(hit) = memo_rpc.lock().unwrap().get(&cache_key) {
                return Ok(hit.clone());
            }
            let params: Value = serde_json::from_str(&params_json).unwrap_or_else(|_| json!({}));
            let res: Result<Value> = h_rpc.block_on(async {
                if method == "session.status" {
                    return Ok(st_rpc.enriched_status().await);
                }
                let want_tsv = method == "game.empire"
                    && params.get("detail").and_then(|x| x.as_str()) == Some("tsv");
                let mut req_params = params;
                if want_tsv {
                    if let Some(obj) = req_params.as_object_mut() {
                        obj.insert("detail".into(), json!("summary"));
                    }
                }
                let mut v = st_rpc
                    .bridge
                    .call_timeout(&method, st_rpc.with_visibility(req_params), Duration::from_secs(15))
                    .await?;
                if method == "game.map" {
                    if let Some(m) = v.get("mode").and_then(|x| x.as_str()) {
                        if m == "region" || m == "city_cross" {
                            let ascii = format_map_text(&v);
                            if let Some(obj) = v.as_object_mut() {
                                obj.insert("ascii".into(), json!(ascii));
                            }
                        }
                    }
                } else if want_tsv {
                    if let Some(tsv) = format_empire_summary_tsv(&v) {
                        return Ok(json!({ "tsv": tsv }));
                    }
                }
                Ok(v)
            });
            *rpc_timer.lock().unwrap() += t0.elapsed().as_millis() as u64;
            match res {
                Ok(val) => {
                    let s = serde_json::to_string(&val).unwrap_or_else(|_| "null".into());
                    memo_rpc.lock().unwrap().insert(cache_key, s.clone());
                    Ok(s)
                }
                Err(e) => Ok(serde_json::to_string(&json!({ "__rpc_error": e.to_string() })).unwrap()),
            }
        })
        .map_err(|e| anyhow!("bind __rpc: {}", e))?;
        globals.set("__rpc", rpc_fn).map_err(|e| anyhow!("set __rpc: {}", e))?;

        // `__log(msg)`
        let logs_cb = logs.clone();
        let log_fn = Function::new(ctx.clone(), move |msg: String| {
            let mut l = logs_cb.lock().unwrap();
            if l.len() < 100 {
                l.push(msg);
            }
        })
        .map_err(|e| anyhow!("bind __log: {}", e))?;
        globals.set("__log", log_fn).map_err(|e| anyhow!("set __log: {}", e))?;

        // `__annotate(json)`
        let ann_cb = annotations.clone();
        let ann_fn = Function::new(ctx.clone(), move |raw: String| -> rquickjs::Result<bool> {
            if let Ok(v) = serde_json::from_str::<Value>(&raw) {
                ann_cb.lock().unwrap().push(v);
                return Ok(true);
            }
            Ok(false)
        })
        .map_err(|e| anyhow!("bind __annotate: {}", e))?;
        globals.set("__annotate", ann_fn).map_err(|e| anyhow!("set __annotate: {}", e))?;

        // `__focus(json)`
        let foc_cb = camera_focus.clone();
        let foc_fn = Function::new(ctx.clone(), move |raw: String| -> rquickjs::Result<bool> {
            if let Ok(v) = serde_json::from_str::<Value>(&raw) {
                *foc_cb.lock().unwrap() = Some(v);
                return Ok(true);
            }
            Ok(false)
        })
        .map_err(|e| anyhow!("bind __focus: {}", e))?;
        globals.set("__focus", foc_fn).map_err(|e| anyhow!("set __focus: {}", e))?;

        // `__order(json)`
        let ord_cb = queued_orders.clone();
        let ord_fn = Function::new(ctx.clone(), move |raw: String| -> rquickjs::Result<String> {
            if !allow_orders && !dry_run {
                return Ok("ORDERS_DISABLED_IN_READ_MODE".into());
            }
            match serde_json::from_str::<Value>(&raw) {
                Ok(v) if v.is_object() => {
                    ord_cb.lock().unwrap().push(v);
                    Ok(String::new())
                }
                _ => Ok("order must be a JSON object".into()),
            }
        })
        .map_err(|e| anyhow!("bind __order: {}", e))?;
        globals.set("__order", ord_fn).map_err(|e| anyhow!("set __order: {}", e))?;

        // Bootstrap clean `console` + `civ` SDK wrapper in JS
        let bootstrap = r#"
const console = {
  log: (...args) => __log(args.map(a => typeof a === 'string' ? a : JSON.stringify(a)).join(' ')),
  warn: (...args) => __log('[warn] ' + args.map(a => typeof a === 'string' ? a : JSON.stringify(a)).join(' ')),
  error: (...args) => __log('[error] ' + args.map(a => typeof a === 'string' ? a : JSON.stringify(a)).join(' ')),
};

function _call(method, params) {
  const raw = __rpc(method, JSON.stringify(params || {}));
  const parsed = JSON.parse(raw);
  if (parsed && typeof parsed === 'object' && parsed.__rpc_error) {
    throw new Error(method + ': ' + parsed.__rpc_error);
  }
  return parsed;
}

const civ = {
  status: () => _call('session.status', {}),
  brief: (opts) => _call('game.turn_brief', opts || {}),
  cities: (opts) => {
    const o = Object.assign({ scope: 'cities', detail: 'summary' }, opts || {});
    if (opts && opts.full) o.detail = 'full';
    return _call('game.empire', o).cities || [];
  },
  units: (opts) => {
    const o = Object.assign({ scope: 'units', detail: 'summary' }, opts || {});
    if (opts && opts.full) o.detail = 'full';
    return _call('game.empire', o).units || [];
  },
  tsv: (scope, opts) => {
    const o = Object.assign({ scope: scope || 'cities', detail: 'tsv' }, opts || {});
    return _call('game.empire', o).tsv || '';
  },
  economy: () => _call('game.empire', { scope: 'economy' }),
  civics: () => _call('game.empire', { scope: 'civics_religion' }),
  victory: () => _call('game.empire', { scope: 'victory' }),
  demographics: () => _call('game.empire', { scope: 'demographics' }).demographics || {},
  research: (mode, targetTech) => {
    const p = { mode: mode || 'available' };
    if (targetTech) p.target_tech = targetTech;
    return _call('game.research', p);
  },
  diplomacy: (playerId) => {
    const p = {};
    if (playerId !== undefined && playerId !== null) p.player_id = playerId;
    return _call('game.diplomacy', p);
  },
  map: {
    region: (x, y, radius) => {
      const p = { mode: 'region', radius: radius || 6 };
      if (x !== undefined && x !== null) p.x = x;
      if (y !== undefined && y !== null) p.y = y;
      return _call('game.map', p);
    },
    cityCross: (cityId) => _call('game.map', { mode: 'city_cross', city_id: cityId }),
    plot: (x, y) => _call('game.simulate', { kind: 'plot_help', x, y }),
    settleSites: () => _call('game.map', { mode: 'settle_sites' }).sites || [],
    workerTasks: () => _call('game.map', { mode: 'worker_tasks' }).tasks || [],
    threats: () => _call('game.map', { mode: 'threats' }).threats || [],
    resources: (includeForeign) => _call('game.map', { mode: 'resources', include_foreign: !!includeForeign }).resources || [],
    borders: () => _call('game.map', { mode: 'borders' }),
  },
  combatOdds: (unitId, targetX, targetY) => _call('game.simulate', { kind: 'combat_odds', unit_id: unitId, target_x: targetX, target_y: targetY }),
  path: (unitId, destX, destY) => _call('game.simulate', { kind: 'path', unit_id: unitId, dest_x: destX, dest_y: destY }),
  plotHelp: (x, y) => _call('game.simulate', { kind: 'plot_help', x, y }),
  pedia: (query, category) => {
    const p = { kind: 'pedia', query };
    if (category) p.category = category;
    return _call('game.simulate', p).results || [];
  },
  annotate: (opts) => { __annotate(JSON.stringify(opts || {})); },
  focusCamera: (x, y) => { __focus(JSON.stringify({ x, y })); },
  focusEntity: (entityKind, entityId) => { __focus(JSON.stringify({ entity_kind: entityKind, entity_id: entityId })); },
  order: (o) => {
    const err = __order(JSON.stringify(o));
    if (err) throw new Error(err);
  },
};
"#;
        ctx.eval::<(), _>(bootstrap)
            .map_err(|e| format_js_error(&ctx, e))?;

        // Wrap user code in an IIFE; if it looks like a bare expression without statements,
        // evaluate it as `return (<code>)`, otherwise run it as a statement body.
        let trimmed = code.trim();
        let looks_like_stmt = trimmed.contains('\n')
            || trimmed.contains(';')
            || trimmed.starts_with("return ")
            || trimmed.starts_with("const ")
            || trimmed.starts_with("let ")
            || trimmed.starts_with("var ")
            || trimmed.starts_with("for ")
            || trimmed.starts_with("for(")
            || trimmed.starts_with("while ")
            || trimmed.starts_with("while(")
            || trimmed.starts_with("do ")
            || trimmed.starts_with("if ")
            || trimmed.starts_with("if(")
            || trimmed.starts_with("switch ")
            || trimmed.starts_with("try ")
            || trimmed.starts_with("throw ")
            || trimmed.starts_with("function ")
            || trimmed.starts_with("class ");
        let wrapped = if !looks_like_stmt {
            format!("JSON.stringify((function() {{ return ({}); }})())", trimmed)
        } else {
            format!("JSON.stringify((function() {{\n{}\n}})())", code)
        };

        let out_val: rquickjs::Value = ctx
            .eval(wrapped.as_bytes())
            .map_err(|e| format_js_error(&ctx, e))?;

        if out_val.is_undefined() || out_val.is_null() {
            Ok("null".to_string())
        } else if let Some(s) = out_val.as_string() {
            Ok(s.to_string().unwrap_or_else(|_| "null".into()))
        } else {
            Ok("null".to_string())
        }
    });

    let raw_json = result_json?;
    let value: Value = serde_json::from_str(&raw_json).unwrap_or(Value::Null);

    let out_logs = logs.lock().unwrap().clone();
    let out_annotations = annotations.lock().unwrap().clone();
    let out_focus = camera_focus.lock().unwrap().clone();
    let out_orders = queued_orders.lock().unwrap().clone();

    Ok(EvalOutcome {
        value,
        logs: out_logs,
        annotations: out_annotations,
        camera_focus: out_focus,
        queued_orders: out_orders,
    })
}

fn format_js_error(ctx: &rquickjs::Ctx<'_>, err: rquickjs::Error) -> anyhow::Error {
    if matches!(err, rquickjs::Error::Exception) {
        let exc = ctx.catch();
        if let Some(obj) = exc.as_object() {
            let name = obj
                .get::<_, String>("name")
                .unwrap_or_else(|_| "Error".into());
            let msg = obj
                .get::<_, String>("message")
                .unwrap_or_else(|_| "JS exception".into());
            let stack = obj.get::<_, String>("stack").unwrap_or_default();
            if stack.is_empty() {
                return anyhow!("JS {}: {}", name, msg);
            }
            return anyhow!(
                "JS {}: {}\n{}",
                name,
                msg,
                stack.lines().take(4).collect::<Vec<_>>().join("\n")
            );
        }
        return anyhow!("JS exception: {:?}", exc);
    }
    anyhow!("JS execution failed (possible timeout or memory limit): {}", err)
}

pub fn check_mode_allows_orders(mode: AgentMode, requested_act: bool, dry_run: bool) -> Result<bool> {
    if !requested_act {
        return Ok(false);
    }
    if dry_run {
        return Ok(true);
    }
    if mode != AgentMode::Copilot {
        return Err(anyhow!(
            "ADVISOR_MODE_READ_ONLY: server is in advisor mode; pass dry_run=true or enable copilot mode via civ4_plan(action='set_mode', mode='copilot')"
        ));
    }
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::discovery::RuntimeConfig;

    fn test_state() -> AppState {
        let tmp = std::env::temp_dir().join("oc4_mcp_js_test");
        AppState::new(RuntimeConfig {
            oc4core: None,
            civ4: None,
            default_mod: None,
            mod_bins: Default::default(),
            documents_dir: tmp,
            read_only_locked: false,
            omniscient: false,
        })
    }

    #[tokio::test]
    async fn test_eval_pure_js_and_console() {
        let st = test_state();
        let res = run_civ4_eval(
            st,
            "console.log('hi', 42); return [1,2,3].map(x => x * 10);".into(),
            false,
            false,
        )
        .await
        .unwrap();
        assert_eq!(res.value, json!([10, 20, 30]));
        assert_eq!(res.logs, vec!["hi 42"]);
    }

    #[tokio::test]
    async fn test_eval_blocks_infinite_loop() {
        let st = test_state();
        let err = run_civ4_eval(st, "while (true) {}".into(), false, false)
            .await
            .unwrap_err();
        assert!(
            err.to_string().to_lowercase().contains("interrupt")
                || err.to_string().to_lowercase().contains("timeout")
                || err.to_string().to_lowercase().contains("failed"),
            "unexpected error: {}",
            err
        );
    }

    #[tokio::test]
    async fn test_eval_blocks_orders_in_read_mode() {
        let st = test_state();
        let err = run_civ4_eval(
            st,
            "civ.order({ kind: 'end_turn' }); return true;".into(),
            false,
            false,
        )
        .await
        .unwrap_err();
        assert!(err.to_string().contains("ORDERS_DISABLED_IN_READ_MODE"));
    }

    #[tokio::test]
    async fn test_eval_buffers_orders_and_annotations_in_act_mode() {
        let st = test_state();
        let res = run_civ4_eval(
            st,
            "civ.annotate({ action: 'add_sign', x: 5, y: 7, label: 'Spot', focus: true }); civ.order({ kind: 'set_research', tech: 'TECH_HUNTING' }); return { queued: 1 };".into(),
            true,
            false,
        )
        .await
        .unwrap();
        assert_eq!(res.value["queued"], 1);
        assert_eq!(res.annotations.len(), 1);
        assert_eq!(res.queued_orders.len(), 1);
        assert_eq!(res.queued_orders[0]["tech"], "TECH_HUNTING");
    }
}
