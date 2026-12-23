use crate::bridge::BridgeClient;
use crate::catalog::CatalogManager;
use crate::discovery::RuntimeConfig;
use crate::format::{format_turn_brief, slice_setup_catalog};
use crate::js::{check_mode_allows_orders, run_civ4_eval};
use crate::store::{write_atomic, LocalStore, TurnReminder};
use anyhow::{anyhow, Result};
use serde_json::{json, Value};
use std::sync::Arc;
use std::time::Duration;
use tokio::sync::RwLock;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AgentMode {
    Copilot,
    Advisor,
}

impl AgentMode {
    pub fn as_str(&self) -> &'static str {
        match self {
            AgentMode::Copilot => "copilot",
            AgentMode::Advisor => "advisor",
        }
    }
}

#[derive(Clone)]
pub struct AppState {
    pub config: RuntimeConfig,
    pub bridge: BridgeClient,
    pub catalog: CatalogManager,
    pub store: LocalStore,
    pub mode: Arc<RwLock<AgentMode>>,
    pub brief_cache: Arc<RwLock<Option<(String, Value)>>>,
}

impl AppState {
    pub fn new(config: RuntimeConfig) -> Self {
        let store = LocalStore::new(config.mcp_dir());
        let bridge = BridgeClient::new(config.clone());
        let catalog = CatalogManager::new(config.clone(), store.clone());
        let initial_mode = if config.read_only_locked {
            AgentMode::Advisor
        } else {
            AgentMode::Copilot
        };
        let state = Self {
            config,
            bridge,
            catalog,
            store,
            mode: Arc::new(RwLock::new(initial_mode)),
            brief_cache: Arc::new(RwLock::new(None)),
        };

        // Background turn_started pre-fetcher: warms brief_cache in RAM immediately on new turn
        // so voice/advisor calls return in <1 ms without waiting for a frame drain.
        let bg = state.clone();
        tokio::spawn(async move {
            let mut rx = bg.bridge.subscribe();
            while let Ok(ev) = rx.recv().await {
                if ev.event == "turn_started" {
                    let st = bg.bridge.try_status().await;
                    let mod_folder = st.get("mod").and_then(|v| v.as_str()).unwrap_or("");
                    if let Ok(raw) = bg
                        .bridge
                        .call("game.turn_brief", bg.with_visibility(json!({})))
                        .await
                    {
                        let sv = raw
                            .get("state_version")
                            .and_then(|v| v.as_str())
                            .unwrap_or("")
                            .to_string();
                        if !sv.is_empty() {
                            let enriched = bg.enrich_turn_brief(raw, mod_folder, None).await;
                            *bg.brief_cache.write().await = Some((sv, enriched));
                        }
                    }
                }
            }
        });

        state
    }

    pub async fn current_mode(&self) -> AgentMode {
        if self.config.read_only_locked {
            return AgentMode::Advisor;
        }
        *self.mode.read().await
    }

    pub fn effective_mod<'a>(&'a self, requested: Option<&'a str>) -> Option<&'a str> {
        requested
            .filter(|s| !s.is_empty())
            .or(self.config.default_mod.as_deref())
    }

    pub(crate) fn with_visibility(&self, mut params: Value) -> Value {
        if self.config.omniscient {
            if let Some(obj) = params.as_object_mut() {
                obj.insert("omniscient".into(), json!(true));
            }
        }
        params
    }

    fn game_key_from_brief(&self, mod_folder: &str, brief: &Value) -> Option<String> {
        let seed = brief.get("map_seed").and_then(|v| v.as_i64()).unwrap_or(0);
        let civ = brief.pointer("/player/civ").and_then(|v| v.as_str())?;
        let leader = brief.pointer("/player/leader").and_then(|v| v.as_str())?;
        Some(LocalStore::game_key(mod_folder, seed, civ, leader))
    }

    async fn enrich_turn_brief(&self, raw_brief: Value, mod_folder: &str, since_turn: Option<i64>) -> Value {
        if let Some(key) = self.game_key_from_brief(mod_folder, &raw_brief) {
            let auto_delta = self.store.record_snapshot_from_brief(&key, &raw_brief);
            let turn = raw_brief.get("turn").and_then(|v| v.as_i64()).unwrap_or(0);
            let delta = match since_turn {
                Some(st) => {
                    let mem = self.store.load_game(&key);
                    mem.history
                        .get(&turn)
                        .and_then(|cur| self.store.delta_since(&key, st, cur))
                        .or(auto_delta)
                }
                None => auto_delta,
            };
            let reminders: Vec<Value> = self
                .store
                .due_reminders(&key, turn)
                .into_iter()
                .filter_map(|r| serde_json::to_value(r).ok())
                .collect();
            return format_turn_brief(&raw_brief, delta.as_ref(), &reminders);
        }
        format_turn_brief(&raw_brief, None, &[])
    }
}

const CIV4_EVAL_DESC: &str = "\
Execute sandboxed ES2020 JavaScript against the fair-play `civ` SDK in a single round-trip (QuickJS: no FS/net, 16 MiB RAM, 150 ms CPU cap). Filter/aggregate locally and `return` only the compact answer you need. Annotations, camera focus, and orders are buffered and committed atomically ONLY if the script finishes without throwing.\n\
\n\
`civ` SDK:\n\
- civ.status() -> {running, phase, mod, turn, year, state_version, waiting_on}\n\
- civ.brief(opts?) -> turn brief ({include_log?, include?:['cities','tech_options','local_map','worker_tasks','diplomacy']})\n\
- civ.cities(opts?) -> city[] ({full?, ids?})\n\
- civ.units(opts?) -> unit[] ({full?, ids?, filter?:'idle'|'workers'|'military'|'damaged'|'settlers', include_actions?})\n\
- civ.tsv('cities'|'units', opts?) -> compact TSV table string\n\
- civ.economy() | civ.civics() | civ.victory() | civ.demographics()\n\
- civ.research(mode?, targetTech?) -> mode:'available'|'path_to'|'completed'|'great_people'\n\
- civ.diplomacy(playerId?) -> met civs, attitudes, deals, tradables, active diplo\n\
- civ.map.region(x?, y?, radius?) -> {ascii, notables, grid, center} (default r=6)\n\
- civ.map.cityCross(cityId) -> BFC tiles (*=worked) + ascii\n\
- civ.map.settleSites() | civ.map.workerTasks() | civ.map.threats() | civ.map.resources(includeForeign?) | civ.map.borders()\n\
- civ.combatOdds(unitId, x, y) | civ.path(unitId, x, y) | civ.plotHelp(x, y) | civ.pedia(query, category?)\n\
- civ.annotate({action:'add_sign'|'highlight'|'clear', x?, y?, label?, color?, border?, highlight?, focus?, clear_previous?, toast?})\n\
- civ.focusCamera(x, y) | civ.focusEntity('city'|'unit', id)\n\
- civ.order(obj) -> queue game order (requires mode='act' + expected_state_version, or dry_run=true). Kinds: set_research{tech}, city_order{city_id,item_type,item,append?}, city_task{city_id,task,...}, unit_mission{unit_id,mission,x?,y?}, unit_action{unit_id,action_id}, unit_promote{unit_id,promotion}, set_sliders{science?,culture?,espionage?}, change_civics{civics}, convert_religion{religion}, answer_popup{popup_id,button}, diplomacy_action{...}, end_turn{}.";

pub fn list_tools() -> Value {
    json!([
        {
            "name": "civ4_brief",
            "description": "Zero-code per-turn strategic digest (~400 tokens, RAM pre-fetched on turn_started): economy, tech, score/rank, pending popups/diplomacy, idle cities/units, alerts, reminders, delta, turn log, and state_version. Pass include=[...] to bundle cities/tech_options/local_map/worker_tasks/diplomacy in one call (ideal for voice).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "since_turn": { "type": "integer", "description": "Filter turn log & delta from turns >= since_turn." },
                    "include_log": { "type": "boolean", "default": true },
                    "include": { "type": "array", "items": { "type": "string", "enum": ["cities", "tech_options", "local_map", "worker_tasks", "diplomacy"] } }
                }
            }
        },
        {
            "name": "civ4_eval",
            "description": CIV4_EVAL_DESC,
            "inputSchema": {
                "type": "object",
                "properties": {
                    "code": { "type": "string", "description": "JS snippet (expression or function body ending in `return ...`)." },
                    "mode": { "type": "string", "enum": ["read", "act"], "default": "read", "description": "'read' blocks civ.order(); 'act' commits queued orders atomically in copilot mode." },
                    "expected_state_version": { "type": "string", "description": "Required when mode='act' commits orders (from civ4_brief / civ.status())." },
                    "dry_run": { "type": "boolean", "default": false, "description": "Validate queued orders without mutating game state." },
                    "wait_next_turn": { "type": "boolean", "default": false, "description": "If orders include end_turn, wait for next human turn and return its brief." }
                },
                "required": ["code"]
            }
        },
        {
            "name": "civ4_setup",
            "description": "Session lifecycle & game configuration: check status, discover valid mod/map/leader/option catalogs, validate NewGameSettings, launch a new game (interactive by default), or list/load/save .CivBeyondSwordSave files.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "action": { "type": "string", "enum": ["status", "list_options", "validate", "start_new_game", "list_saves", "load_save", "save_game"] },
                    "mod": { "type": "string", "description": "Optional mod name/path (defaults to server --default-mod)." },
                    "category": { "type": "string", "enum": ["overview", "maps", "sizes", "climates", "sea_levels", "eras", "speeds", "handicaps", "leaders", "civs", "options", "victories", "mods", "saves"] },
                    "map_script": { "type": "string", "description": "For list_options: return custom mapOptions for a specific map script." },
                    "refresh": { "type": "boolean", "description": "For list_options: force fresh catalog dump." },
                    "config": { "type": "object", "description": "For validate/start_new_game: NewGameSettings (map_script, world_size, climate, sea_level, era, game_speed, handicap, civilization, leader, players, seed, options, victories, map_options, slots, advanced_start_points)." },
                    "headless": { "type": "boolean", "default": false, "description": "For start_new_game/load_save: run without GUI window." },
                    "path": { "type": "string", "description": "For load_save / save_game: full save file path." }
                },
                "required": ["action"]
            }
        },
        {
            "name": "civ4_wait_turn",
            "description": "Wait for AI turns to finish (or a diplomacy interrupt) and immediately return the new turn brief.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "min_turn": { "type": "integer", "description": "Wait until turn >= min_turn." },
                    "timeout_ms": { "type": "integer", "default": 30000 }
                }
            }
        },
        {
            "name": "civ4_plan",
            "description": "Read/update persistent per-game advisor strategy notes & turn reminders (My Games/openciv4/mcp/), or switch between copilot and read-only advisor mode.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "action": { "type": "string", "enum": ["get", "set", "clear", "set_mode"] },
                    "strategy_summary": { "type": "string" },
                    "goals": { "type": "array", "items": { "type": "string" } },
                    "reminders": { "type": "array", "items": { "type": "object", "properties": { "turn": { "type": "integer" }, "note": { "type": "string" } }, "required": ["turn", "note"] } },
                    "notes": { "type": "array", "items": { "type": "string" } },
                    "mode": { "type": "string", "enum": ["copilot", "advisor"] }
                },
                "required": ["action"]
            }
        }
    ])
}

pub fn list_resources() -> Value {
    json!([
        {
            "uri": "civ4://session/status",
            "name": "Session Status",
            "description": "Live oc4core session, turn, phase, and state_version",
            "mimeType": "application/json"
        },
        {
            "uri": "civ4://game/turn-brief",
            "name": "Current Turn Brief",
            "description": "Compact Tier-0 strategic digest for the active turn (updates on turn_started)",
            "mimeType": "application/json"
        },
        {
            "uri": "civ4://catalog/setup",
            "name": "Game Setup Catalog",
            "description": "Available maps, sizes, speeds, handicaps, options, victories, and leader overview",
            "mimeType": "application/json"
        },
        {
            "uri": "civ4://catalog/rules/techs",
            "name": "Mod Tech Tree Table",
            "description": "Compact static tech list with eras, costs, and prerequisites",
            "mimeType": "application/json"
        },
        {
            "uri": "civ4://catalog/rules/units",
            "name": "Mod Units Table",
            "description": "Compact static unit list with combat, moves, costs, and tech prereqs",
            "mimeType": "application/json"
        },
        {
            "uri": "civ4://catalog/rules/buildings",
            "name": "Mod Buildings Table",
            "description": "Compact static building list with costs and tech prereqs",
            "mimeType": "application/json"
        },
        {
            "uri": "civ4://catalog/rules/civics",
            "name": "Mod Civics Table",
            "description": "Compact static civics list with categories and tech prereqs",
            "mimeType": "application/json"
        },
        {
            "uri": "civ4://catalog/rules/improvements",
            "name": "Mod Improvements Table",
            "description": "Compact static tile improvements and base yield changes",
            "mimeType": "application/json"
        },
        {
            "uri": "civ4://catalog/rules/resources",
            "name": "Mod Resources Table",
            "description": "Compact static bonuses with reveal/trade techs, yields, happy/health",
            "mimeType": "application/json"
        }
    ])
}

pub fn list_prompts() -> Value {
    json!([
        {
            "name": "configure_new_game",
            "description": "Translate player preferences into a validated Civ4 NewGameSettings configuration and launch the game on confirmation.",
            "arguments": [
                { "name": "preferences", "description": "Desired vibe, difficulty, map style, leader traits, speed, or mod.", "required": true }
            ]
        },
        {
            "name": "turn_advisor",
            "description": "Structured turn-by-turn strategic audit: urgent alerts & popups -> cities & workers -> tech/civics -> diplomacy & trades -> military.",
            "arguments": []
        },
        {
            "name": "opening_analysis",
            "description": "Turn 0 starting location analysis: settle in place vs move 1 tile, initial build queue, worker micro, and opening tech path.",
            "arguments": []
        },
        {
            "name": "war_room",
            "description": "Tactical war briefing: visible enemy stacks, combat odds, reinforcement paths, and city defense/capture plan.",
            "arguments": [
                { "name": "target", "description": "Optional rival leader or city name to focus on.", "required": false }
            ]
        }
    ])
}

pub fn get_prompt(name: &str, args: &Value) -> Result<Value> {
    let text = match name {
        "configure_new_game" => {
            let prefs = args.get("preferences").and_then(|v| v.as_str()).unwrap_or("balanced fun game");
            format!(
                "Help the user design a Civilization IV: Beyond the Sword game matching: \"{}\".\n\
                 1. Call `civ4_setup(action='list_options')` (and `category='leaders'` or `map_script=...` as needed) to use exact valid options for the active mod.\n\
                 2. Propose a concise configuration (leader/civ + why it fits, map script + custom mapOptions, world size, speed, difficulty, game options, victories) and validate it with `civ4_setup(action='validate', config=...)`.\n\
                 3. Once confirmed (or if the user already asked to launch), call `civ4_setup(action='start_new_game', config=...)` and follow up with a brief Turn 0 opening assessment.",
                prefs
            )
        }
        "turn_advisor" => {
            "Act as an expert Civilization IV strategist reviewing the current turn:\n\
             1. Call `civ4_brief` first (single low-token digest).\n\
             2. If alerts, idle cities/units, pending popups, or strategic inflection points warrant deeper inspection, run ONE `civ4_eval` script combining only the needed `civ.*` calls and returning a compact summary.\n\
             3. Organize concise, concrete advice into: (a) Urgent decisions/threats, (b) City & worker micro, (c) Research & civics timing, (d) Diplomacy & trade checks.\n\
             4. Use `civ.annotate(...)` inside `civ4_eval` to highlight key tiles on the live map when helpful."
                .to_string()
        }
        "opening_analysis" => {
            "Analyze Turn 0 for the player:\n\
             1. Call `civ4_brief`, then run ONE `civ4_eval` script that inspects `civ.units()`, `civ.map.region(settler.x, settler.y, 4)`, `civ.map.settleSites()`, and `civ.research('available')`.\n\
             2. Evaluate settling in place vs moving 1 tile (fresh water, plains-hill 2-hammer capital, food resources, coast, forest chops).\n\
             3. Recommend the opening 15-turn build order (Worker-first vs Work Boat vs Warrior) and first 2-3 techs, and mark the recommended capital spot with `civ.annotate({action:'add_sign', ..., highlight:true, focus:true, clear_previous:true})`."
                .to_string()
        }
        "war_room" => {
            let target = args.get("target").and_then(|v| v.as_str()).unwrap_or("current enemy");
            format!(
                "Prepare a concise tactical war room briefing focused on: {}.\n\
                 1. Call `civ4_brief`, then run ONE `civ4_eval` script combining `civ.map.threats()`, `civ.units({{filter:'military'}})` (plus `civ.combatOdds` and `civ.path` for key engagements), and `civ.diplomacy()`.\n\
                 2. Recommend attack order (siege/collateral first, promotions, terrain defense) and highlight key target/chokepoint tiles via `civ.annotate`.",
                target
            )
        }
        _ => return Err(anyhow!("unknown prompt: {}", name)),
    };
    Ok(json!({
        "description": name,
        "messages": [
            { "role": "user", "content": { "type": "text", "text": text } }
        ]
    }))
}

pub async fn read_resource(state: &AppState, uri: &str) -> Result<Value> {
    let content = match uri {
        "civ4://session/status" => {
            let mut st = state.bridge.try_status().await;
            if let Some(obj) = st.as_object_mut() {
                obj.insert("agent_mode".into(), json!(state.current_mode().await.as_str()));
                obj.insert(
                    "visibility".into(),
                    json!(if state.config.omniscient { "omniscient" } else { "fair_play" }),
                );
            }
            st
        }
        "civ4://game/turn-brief" => {
            let st = state.bridge.try_status().await;
            let mod_folder = st.get("mod").and_then(|v| v.as_str()).unwrap_or("");
            let raw = state
                .bridge
                .call("game.turn_brief", state.with_visibility(json!({})))
                .await?;
            state.enrich_turn_brief(raw, mod_folder, None).await
        }
        "civ4://catalog/setup" => {
            let st = state.bridge.try_status().await;
            let mod_name = st.get("mod").and_then(|v| v.as_str()).filter(|s| !s.is_empty());
            let cat = state.catalog.get_catalog(mod_name, false).await?;
            slice_setup_catalog(&cat, None, None)
        }
        u if u.starts_with("civ4://catalog/rules/") => {
            let table = u.trim_start_matches("civ4://catalog/rules/");
            let st = state.bridge.try_status().await;
            let mod_name = st.get("mod").and_then(|v| v.as_str()).filter(|s| !s.is_empty());
            let cat = state.catalog.get_catalog(mod_name, false).await?;
            cat.pointer(&format!("/rules/{}", table))
                .cloned()
                .ok_or_else(|| anyhow!("unknown rules table '{}'", table))?
        }
        _ => return Err(anyhow!("unknown resource uri: {}", uri)),
    };

    Ok(json!({
        "contents": [{
            "uri": uri,
            "mimeType": "application/json",
            "text": serde_json::to_string(&content)?
        }]
    }))
}

pub async fn call_tool(state: &AppState, name: &str, args: Value) -> Result<Value> {
    let text_reply = |v: Value| -> Result<Value> {
        Ok(json!({
            "content": [{ "type": "text", "text": serde_json::to_string(&v)? }]
        }))
    };

    match name {
        "civ4_brief" => {
            let since_turn = args.get("since_turn").and_then(|v| v.as_i64());
            let include_log = args.get("include_log").and_then(|v| v.as_bool()).unwrap_or(true);
            let has_include = args
                .get("include")
                .and_then(|v| v.as_array())
                .map(|a| !a.is_empty())
                .unwrap_or(false);
            let st = state.bridge.try_status().await;
            let sv = st.get("state_version").and_then(|v| v.as_str()).unwrap_or("");
            if since_turn.is_none() && include_log && !has_include && !sv.is_empty() {
                if let Some((ref cached_sv, ref cached_val)) = *state.brief_cache.read().await {
                    if cached_sv == sv {
                        return text_reply(cached_val.clone());
                    }
                }
            }
            let mod_folder = st.get("mod").and_then(|v| v.as_str()).unwrap_or("");
            let raw = state
                .bridge
                .call("game.turn_brief", state.with_visibility(args))
                .await?;
            let enriched = state.enrich_turn_brief(raw, mod_folder, since_turn).await;
            if since_turn.is_none() && include_log && !has_include {
                if let Some(new_sv) = enriched.get("state_version").and_then(|v| v.as_str()) {
                    *state.brief_cache.write().await = Some((new_sv.to_string(), enriched.clone()));
                }
            }
            text_reply(enriched)
        }

        "civ4_eval" => {
            let code = args
                .get("code")
                .and_then(|v| v.as_str())
                .ok_or_else(|| anyhow!("missing required 'code' string"))?
                .to_string();
            let mode_str = args.get("mode").and_then(|v| v.as_str()).unwrap_or("read");
            let requested_act = match mode_str {
                "read" => false,
                "act" => true,
                other => return Err(anyhow!("mode must be 'read' or 'act', got '{}'", other)),
            };
            let dry_run = args.get("dry_run").and_then(|v| v.as_bool()).unwrap_or(false);
            let wait_next = args
                .get("wait_next_turn")
                .and_then(|v| v.as_bool())
                .unwrap_or(false);
            let expected_sv = args
                .get("expected_state_version")
                .and_then(|v| v.as_str())
                .filter(|s| !s.is_empty())
                .map(|s| s.to_string());

            let allow_orders = match check_mode_allows_orders(
                state.current_mode().await,
                requested_act,
                dry_run,
            ) {
                Ok(v) => v,
                Err(e) => {
                    return text_reply(json!({
                        "ok": false,
                        "error": "ADVISOR_MODE_READ_ONLY",
                        "message": e.to_string()
                    }));
                }
            };

            let outcome = run_civ4_eval(state.clone(), code, allow_orders, dry_run).await?;

            // Apply buffered map annotations & camera focus only after clean script completion.
            let mut annotations_applied = 0usize;
            for ann in &outcome.annotations {
                if state.bridge.call("ui.annotate_map", ann.clone()).await.is_ok() {
                    annotations_applied += 1;
                }
            }
            let mut camera_focused = false;
            if let Some(ref foc) = outcome.camera_focus {
                if state.bridge.call("ui.focus_camera", foc.clone()).await.is_ok() {
                    camera_focused = true;
                }
            }

            // Build compact response omitting empty auxiliary fields.
            let mut resp = serde_json::Map::new();
            resp.insert("result".into(), outcome.value);
            if !outcome.logs.is_empty() {
                resp.insert("logs".into(), json!(outcome.logs));
            }
            if annotations_applied > 0 {
                resp.insert("annotations_applied".into(), json!(annotations_applied));
            }
            if camera_focused {
                resp.insert("camera_focused".into(), json!(true));
            }

            // Commit buffered game orders atomically in a single engine batch.
            if !outcome.queued_orders.is_empty() {
                let sv_for_exec = match expected_sv {
                    Some(s) => s,
                    None if dry_run => state
                        .bridge
                        .try_status()
                        .await
                        .get("state_version")
                        .and_then(|v| v.as_str())
                        .unwrap_or("")
                        .to_string(),
                    None => {
                        return text_reply(json!({
                            "ok": false,
                            "error": "MISSING_EXPECTED_STATE_VERSION",
                            "message": "Pass expected_state_version (from civ4_brief or civ.status()) when committing orders in mode='act'.",
                            "queued_orders_count": outcome.queued_orders.len()
                        }));
                    }
                };

                let before_turn = if wait_next {
                    state
                        .bridge
                        .try_status()
                        .await
                        .get("turn")
                        .and_then(|v| v.as_i64())
                } else {
                    None
                };

                let exec_res = state
                    .bridge
                    .call(
                        "game.execute_orders",
                        json!({
                            "expected_state_version": sv_for_exec,
                            "orders": outcome.queued_orders,
                            "dry_run": dry_run
                        }),
                    )
                    .await?;

                if exec_res.get("mutated").and_then(|v| v.as_bool()) == Some(true) {
                    *state.brief_cache.write().await = None;
                }
                let exec_ok = exec_res.get("ok").and_then(|v| v.as_bool()) == Some(true);
                resp.insert("orders".into(), exec_res);

                if wait_next && !dry_run && exec_ok {
                    let target_turn = before_turn.map(|t| t + 1);
                    if let Ok(st) = state
                        .bridge
                        .wait_for_human_turn(target_turn, Duration::from_secs(30))
                        .await
                    {
                        let mod_folder = st
                            .get("mod")
                            .and_then(|v| v.as_str())
                            .unwrap_or("")
                            .to_string();
                        if let Ok(raw) = state
                            .bridge
                            .call("game.turn_brief", state.with_visibility(json!({})))
                            .await
                        {
                            let nb = state.enrich_turn_brief(raw, &mod_folder, None).await;
                            resp.insert("next_turn_brief".into(), nb);
                        }
                        resp.insert("next_session".into(), st);
                    }
                }
            }

            text_reply(Value::Object(resp))
        }

        "civ4_setup" => {
            let action = args
                .get("action")
                .and_then(|v| v.as_str())
                .ok_or_else(|| anyhow!("missing required 'action'"))?;
            let mod_name = state.effective_mod(args.get("mod").and_then(|v| v.as_str()));

            match action {
                "status" => {
                    let mut st = state.bridge.try_status().await;
                    if let Some(obj) = st.as_object_mut() {
                        obj.insert("agent_mode".into(), json!(state.current_mode().await.as_str()));
                        obj.insert("read_only_locked".into(), json!(state.config.read_only_locked));
                        obj.insert(
                            "visibility".into(),
                            json!(if state.config.omniscient { "omniscient" } else { "fair_play" }),
                        );
                    }
                    text_reply(st)
                }

                "list_options" => {
                    let cat_slice = args.get("category").and_then(|v| v.as_str());
                    let map_script = args.get("map_script").and_then(|v| v.as_str());
                    let refresh = args.get("refresh").and_then(|v| v.as_bool()).unwrap_or(false);
                    let catalog = state.catalog.get_catalog(mod_name, refresh).await?;
                    text_reply(slice_setup_catalog(&catalog, cat_slice, map_script))
                }

                "validate" => {
                    let cfg = args
                        .get("config")
                        .ok_or_else(|| anyhow!("missing required 'config' object"))?;
                    let catalog = state.catalog.get_catalog(mod_name, false).await?;
                    let mut res = state.catalog.validate_config(&catalog, cfg);
                    let st = state.bridge.try_status().await;
                    if st.get("running").and_then(|v| v.as_bool()) == Some(true)
                        && mod_name.unwrap_or("") == st.get("mod").and_then(|v| v.as_str()).unwrap_or("")
                    {
                        if let Ok(live) = state
                            .bridge
                            .call("session.validate_new_game", json!({ "config": cfg }))
                            .await
                        {
                            if live.get("valid").and_then(|v| v.as_bool()) == Some(false) {
                                if let Some(errs) = live.get("errors").and_then(|v| v.as_array()) {
                                    if let Some(target_errs) =
                                        res.get_mut("errors").and_then(|v| v.as_array_mut())
                                    {
                                        for e in errs {
                                            target_errs.push(e.clone());
                                        }
                                    }
                                    res["valid"] = json!(false);
                                }
                            }
                        }
                    }
                    text_reply(res)
                }

                "start_new_game" => {
                    let cfg = args
                        .get("config")
                        .ok_or_else(|| anyhow!("missing required 'config' object"))?;
                    let headless = args.get("headless").and_then(|v| v.as_bool()).unwrap_or(false);

                    let catalog = state.catalog.get_catalog(mod_name, false).await?;
                    let validation = state.catalog.validate_config(&catalog, cfg);
                    if validation.get("valid").and_then(|v| v.as_bool()) != Some(true) {
                        return text_reply(json!({
                            "ok": false,
                            "error": "INVALID_CONFIG",
                            "validation": validation
                        }));
                    }

                    let cfg_path = state.config.mcp_dir().join("launch_new_game.json");
                    write_atomic(&cfg_path, &serde_json::to_vec_pretty(cfg)?)?;

                    *state.brief_cache.write().await = None;
                    let st = state
                        .bridge
                        .launch_oc4core(mod_name, Some(&cfg_path), None, headless)
                        .await?;
                    let mod_folder = st.get("mod").and_then(|v| v.as_str()).unwrap_or("");
                    let brief = match state
                        .bridge
                        .call("game.turn_brief", state.with_visibility(json!({})))
                        .await
                    {
                        Ok(raw) => {
                            let enriched = state.enrich_turn_brief(raw, mod_folder, None).await;
                            if let Some(sv) = enriched.get("state_version").and_then(|v| v.as_str()) {
                                *state.brief_cache.write().await = Some((sv.to_string(), enriched.clone()));
                            }
                            enriched
                        }
                        Err(_) => Value::Null,
                    };
                    text_reply(json!({
                        "ok": true,
                        "session": st,
                        "turn_brief": brief
                    }))
                }

                "list_saves" => {
                    let st = state.bridge.try_status().await;
                    if st.get("running").and_then(|v| v.as_bool()) == Some(true) {
                        if let Ok(cat) = state
                            .bridge
                            .call("catalog.dump", json!({ "include_rules": false }))
                            .await
                        {
                            return text_reply(json!({ "saves": cat["saves"] }));
                        }
                    }
                    let cat = state.catalog.get_catalog(mod_name, false).await?;
                    text_reply(json!({ "saves": cat["saves"] }))
                }

                "save_game" => {
                    let path = args.get("path").and_then(|v| v.as_str()).unwrap_or("");
                    let res = state
                        .bridge
                        .call("session.save", json!({ "path": path }))
                        .await?;
                    text_reply(res)
                }

                "load_save" => {
                    let path_str = args
                        .get("path")
                        .and_then(|v| v.as_str())
                        .ok_or_else(|| anyhow!("'path' is required for action='load_save'"))?;
                    let headless = args.get("headless").and_then(|v| v.as_bool()).unwrap_or(false);

                    *state.brief_cache.write().await = None;
                    let st = state.bridge.try_status().await;
                    let new_st = if st.get("running").and_then(|v| v.as_bool()) == Some(true)
                        && !headless
                        && mod_name.is_none()
                    {
                        let prev_pid = st.get("pid").and_then(|v| v.as_u64());
                        let _ = state
                            .bridge
                            .call("session.load", json!({ "path": path_str }))
                            .await?;
                        state
                            .bridge
                            .wait_for_relaunch(prev_pid, Duration::from_secs(45))
                            .await?
                    } else {
                        state
                            .bridge
                            .launch_oc4core(mod_name, None, Some(std::path::Path::new(path_str)), headless)
                            .await?
                    };
                    let mod_folder = new_st.get("mod").and_then(|v| v.as_str()).unwrap_or("");
                    let brief = match state
                        .bridge
                        .call("game.turn_brief", state.with_visibility(json!({})))
                        .await
                    {
                        Ok(raw) => state.enrich_turn_brief(raw, mod_folder, None).await,
                        Err(_) => Value::Null,
                    };
                    text_reply(json!({
                        "ok": true,
                        "session": new_st,
                        "turn_brief": brief
                    }))
                }

                _ => Err(anyhow!("unknown civ4_setup action '{}'", action)),
            }
        }

        "civ4_wait_turn" => {
            let min_turn = args.get("min_turn").and_then(|v| v.as_i64());
            let timeout_ms = args
                .get("timeout_ms")
                .and_then(|v| v.as_u64())
                .unwrap_or(30_000)
                .min(120_000);
            let st = state
                .bridge
                .wait_for_human_turn(min_turn, Duration::from_millis(timeout_ms))
                .await?;
            let mod_folder = st.get("mod").and_then(|v| v.as_str()).unwrap_or("");
            let brief = if st.get("phase").and_then(|v| v.as_str()) == Some("human_turn") {
                match state
                    .bridge
                    .call("game.turn_brief", state.with_visibility(json!({})))
                    .await
                {
                    Ok(raw) => state.enrich_turn_brief(raw, mod_folder, None).await,
                    Err(_) => Value::Null,
                }
            } else {
                Value::Null
            };
            text_reply(json!({ "session": st, "turn_brief": brief }))
        }

        "civ4_plan" => {
            let action = args
                .get("action")
                .and_then(|v| v.as_str())
                .ok_or_else(|| anyhow!("missing 'action'"))?;
            if action == "set_mode" {
                if state.config.read_only_locked {
                    return text_reply(json!({
                        "ok": false,
                        "error": "READ_ONLY_LOCKED",
                        "mode": "advisor"
                    }));
                }
                let next = match args.get("mode").and_then(|v| v.as_str()) {
                    Some("advisor") => AgentMode::Advisor,
                    Some("copilot") => AgentMode::Copilot,
                    other => return Err(anyhow!("mode must be 'copilot' or 'advisor', got {:?}", other)),
                };
                *state.mode.write().await = next;
                return text_reply(json!({ "ok": true, "mode": next.as_str() }));
            }

            let st = state.bridge.try_status().await;
            let mod_folder = st.get("mod").and_then(|v| v.as_str()).unwrap_or("");
            let brief = state
                .bridge
                .call("game.turn_brief", json!({ "include_log": false }))
                .await?;
            let key = state
                .game_key_from_brief(mod_folder, &brief)
                .ok_or_else(|| anyhow!("no active game to attach turn plan to"))?;
            let turn = brief.get("turn").and_then(|v| v.as_i64()).unwrap_or(0);

            match action {
                "get" => {
                    let mem = state.store.load_game(&key);
                    text_reply(json!({ "game_key": key, "plan": mem.plan }))
                }
                "clear" => {
                    let mut mem = state.store.load_game(&key);
                    mem.plan = Default::default();
                    mem.plan.game_key = key.clone();
                    state.store.save_game(&key, &mem)?;
                    text_reply(json!({ "ok": true, "game_key": key }))
                }
                "set" => {
                    let mut mem = state.store.load_game(&key);
                    mem.plan.game_key = key.clone();
                    mem.plan.updated_turn = Some(turn);
                    if let Some(s) = args.get("strategy_summary").and_then(|v| v.as_str()) {
                        mem.plan.strategy_summary = s.to_string();
                    }
                    if let Some(g) = args.get("goals").and_then(|v| v.as_array()) {
                        mem.plan.goals = g
                            .iter()
                            .filter_map(|x| x.as_str().map(|s| s.to_string()))
                            .collect();
                    }
                    if let Some(n) = args.get("notes").and_then(|v| v.as_array()) {
                        mem.plan.notes = n
                            .iter()
                            .filter_map(|x| x.as_str().map(|s| s.to_string()))
                            .collect();
                    }
                    if let Some(r) = args.get("reminders").and_then(|v| v.as_array()) {
                        mem.plan.reminders = r
                            .iter()
                            .filter_map(|x| serde_json::from_value::<TurnReminder>(x.clone()).ok())
                            .collect();
                    }
                    state.store.save_game(&key, &mem)?;
                    text_reply(json!({ "ok": true, "game_key": key, "plan": mem.plan }))
                }
                _ => Err(anyhow!("unknown civ4_plan action '{}'", action)),
            }
        }

        _ => Err(anyhow!("unknown tool: {}", name)),
    }
}
