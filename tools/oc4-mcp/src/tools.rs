use crate::bridge::BridgeClient;
use crate::catalog::CatalogManager;
use crate::discovery::RuntimeConfig;
use crate::format::{format_empire_summary_tsv, format_map_text, format_turn_brief, slice_setup_catalog};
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

    fn with_visibility(&self, mut params: Value) -> Value {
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

pub fn list_tools() -> Value {
    json!([
        {
            "name": "list_setup_options",
            "description": "Discover valid Civ4 setup options (maps, custom mapOptions, world sizes, climates, sea levels, eras, speeds, handicaps, leaders with traits/UU/UB, game options, victories, mods, saves). Works before a game is running.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "mod": { "type": "string", "description": "Optional mod name/path (empty for vanilla BtS)." },
                    "category": { "type": "string", "enum": ["overview", "maps", "sizes", "climates", "sea_levels", "eras", "speeds", "handicaps", "leaders", "civs", "options", "victories", "mods", "saves"] },
                    "map_script": { "type": "string", "description": "Return custom mapOptions for a specific map script (e.g. 'Continents')." },
                    "refresh": { "type": "boolean", "description": "Force fresh catalog dump from oc4core." }
                }
            }
        },
        {
            "name": "validate_game_config",
            "description": "Validate a NewGameSettings config (map, size, speed, handicap, civ/leader, options, victories, map_options, slots) before launching.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "mod": { "type": "string" },
                    "config": { "type": "object", "description": "NewGameSettings object (short or prefixed Civ4 keys accepted)." }
                },
                "required": ["config"]
            }
        },
        {
            "name": "start_new_game",
            "description": "Configure and launch a new Civ4 game in oc4core (defaults to interactive --play window; set headless=true for headless). Waits for Turn 0 and returns session status + Turn 0 brief.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "mod": { "type": "string" },
                    "config": { "type": "object", "description": "NewGameSettings: map_script, world_size, climate, sea_level, era, game_speed, handicap, civilization, leader, players, seed, options, victories, map_options, slots, advanced_start_points." },
                    "headless": { "type": "boolean", "default": false }
                },
                "required": ["config"]
            }
        },
        {
            "name": "manage_save",
            "description": "List saved games, load a .CivBeyondSwordSave into oc4core, or save the active game.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "action": { "type": "string", "enum": ["list", "load", "save"] },
                    "path": { "type": "string", "description": "Full path for load or custom save destination." },
                    "mod": { "type": "string" },
                    "headless": { "type": "boolean", "default": false }
                },
                "required": ["action"]
            }
        },
        {
            "name": "get_session_status",
            "description": "Fast, low-token health & turn phase check (works even during AI turns). Returns running, phase, mod, turn, year, state_version, mode, visibility, waiting_on.",
            "inputSchema": { "type": "object", "properties": {} }
        },
        {
            "name": "wait_for_turn",
            "description": "Wait for AI turns to finish (or a popup/diplomacy interrupt) and immediately return the new turn brief.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "min_turn": { "type": "integer", "description": "Wait until turn >= min_turn." },
                    "timeout_ms": { "type": "integer", "default": 30000 }
                }
            }
        },
        {
            "name": "get_turn_brief",
            "description": "Primary one-shot per-turn advisor digest (~400 tokens, RAM pre-fetched on turn_started): economy, tech, score/rank, pending popups/diplomacy, idle cities/units, alerts, reminders, delta, and turn log. Pass include=[...] to bundle cities/tech_options/local_map/worker_tasks/diplomacy in a single round-trip (ideal for voice).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "since_turn": { "type": "integer", "description": "Filter turn log & delta from turns >= since_turn." },
                    "include_log": { "type": "boolean", "default": true },
                    "include": { "type": "array", "items": { "type": "string", "enum": ["cities", "tech_options", "local_map", "worker_tasks", "diplomacy"] }, "description": "Optional single-round-trip bundle." }
                }
            }
        },
        {
            "name": "inspect_empire",
            "description": "Targeted empire deep-dive by scope (cities, units, civics_religion, economy, victory, demographics). detail='summary' returns compact TSV for cities/units (~60% fewer tokens); use ids=[...] with detail='full' for deep drill-down.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "scope": { "type": "string", "enum": ["cities", "units", "civics_religion", "economy", "victory", "demographics"] },
                    "detail": { "type": "string", "enum": ["summary", "full"], "default": "summary" },
                    "ids": { "type": "array", "items": { "type": "integer" } },
                    "filter": { "type": "string", "enum": ["idle", "workers", "military", "damaged", "settlers"] },
                    "include_actions": { "type": "boolean", "description": "For units full: force scanning all dynamic ActionInfos/spells." }
                },
                "required": ["scope"]
            }
        },
        {
            "name": "inspect_research",
            "description": "Inspect available technologies (with turns, beakers, unlocks), shortest prerequisite path to a target_tech, completed techs, or Great People timelines.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "mode": { "type": "string", "enum": ["available", "path_to", "completed", "great_people"], "default": "available" },
                    "target_tech": { "type": "string", "description": "Required for mode='path_to' (e.g. 'LIBERALISM' or 'TECH_CIVIL_SERVICE')." }
                }
            }
        },
        {
            "name": "inspect_diplomacy",
            "description": "Inspect met civilizations (fair-play), attitudes + modifier breakdowns, espionage-gated power/research, active deals, tradable techs/resources, and active diplomacy screen.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "player_id": { "type": "integer", "description": "Optional specific met player ID." }
                }
            }
        },
        {
            "name": "inspect_map",
            "description": "Token-efficient fog-of-war-safe map intelligence: compact ASCII grid + sparse notables for region or city_cross (*=worked), ranked settle_sites, worker_tasks (unimproved city tiles), visible threats, revealed resources, or known borders.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "mode": { "type": "string", "enum": ["region", "city_cross", "settle_sites", "worker_tasks", "threats", "resources", "borders"], "default": "region" },
                    "x": { "type": "integer" },
                    "y": { "type": "integer" },
                    "radius": { "type": "integer", "default": 6, "minimum": 1, "maximum": 12 },
                    "city_id": { "type": "integer" },
                    "include_foreign": { "type": "boolean", "default": false }
                }
            }
        },
        {
            "name": "simulate_or_query",
            "description": "Exact deterministic engine calculators & mod-aware Civilopedia: combat_odds, FAStar path turn-count, plot_help tooltip, or pedia lookup for any unit/building/tech/civic/promotion/resource.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "kind": { "type": "string", "enum": ["combat_odds", "path", "plot_help", "pedia"] },
                    "unit_id": { "type": "integer" },
                    "target_x": { "type": "integer" },
                    "target_y": { "type": "integer" },
                    "dest_x": { "type": "integer" },
                    "dest_y": { "type": "integer" },
                    "x": { "type": "integer" },
                    "y": { "type": "integer" },
                    "query": { "type": "string" },
                    "category": { "type": "string", "enum": ["tech", "unit", "building", "civic", "promotion", "improvement", "resource", "leader"] }
                },
                "required": ["kind"]
            }
        },
        {
            "name": "annotate_map",
            "description": "Place or clear advisor map signs and colored tile highlights on a dedicated advisor layer inside oc4core, with optional camera focus, auto-clear of previous marks, and HUD toast.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "action": { "type": "string", "enum": ["add_sign", "highlight", "clear"] },
                    "x": { "type": "integer" },
                    "y": { "type": "integer" },
                    "label": { "type": "string" },
                    "color": { "type": "array", "items": { "type": "number" }, "description": "[r,g,b,a] in 0..1" },
                    "border": { "type": "boolean", "default": false },
                    "highlight": { "type": "boolean", "default": false, "description": "Also highlight the tile when action='add_sign'." },
                    "focus": { "type": "boolean", "default": false, "description": "Pan the camera to (x,y) in the same call." },
                    "clear_previous": { "type": "boolean", "default": false, "description": "Clear old advisor signs/highlights first." },
                    "toast": { "type": "string", "description": "Optional brief HUD banner message (does not pollute turn log)." }
                },
                "required": ["action"]
            }
        },
        {
            "name": "focus_camera",
            "description": "Pan the live oc4core camera to a map coordinate, city, or unit being discussed.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "x": { "type": "integer" },
                    "y": { "type": "integer" },
                    "entity_kind": { "type": "string", "enum": ["city", "unit"] },
                    "entity_id": { "type": "integer" }
                }
            }
        },
        {
            "name": "manage_turn_plan",
            "description": "Read/update persistent per-game advisor strategy notes & turn reminders (stored in My Games/openciv4/mcp/), or toggle between copilot and advisor modes.",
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
        },
        {
            "name": "execute_orders",
            "description": "Validate (dry_run=true) or execute a batch of game orders in copilot mode. Requires expected_state_version to prevent stale actions. Kinds: set_research, city_order, city_task, unit_mission, unit_action, unit_promote, set_sliders, change_civics, convert_religion, answer_popup, diplomacy_action, end_turn.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "expected_state_version": { "type": "string", "description": "Must match current state_version from get_turn_brief / get_session_status." },
                    "orders": { "type": "array", "items": { "type": "object" } },
                    "dry_run": { "type": "boolean", "default": false },
                    "wait_next_turn": { "type": "boolean", "default": false, "description": "If ending turn, wait for next human turn and return its turn brief." }
                },
                "required": ["expected_state_version", "orders"]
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
                 1. Call `list_setup_options` (and `category='leaders'` or `map_script=...` as needed) to use exact valid options for the active mod.\n\
                 2. Propose a concise configuration (leader/civ + why it fits, map script + custom mapOptions, world size, speed, difficulty, game options, victories) and validate it with `validate_game_config`.\n\
                 3. Once confirmed (or if the user already asked to launch), call `start_new_game` and follow up with a brief Turn 0 opening assessment.",
                prefs
            )
        }
        "turn_advisor" => {
            "Act as an expert Civilization IV strategist reviewing the current turn:\n\
             1. Call `get_turn_brief` first (single low-token digest).\n\
             2. Only drill into `inspect_empire`, `inspect_research`, `inspect_diplomacy`, or `inspect_map` where alerts, idle cities/units, pending popups, or strategic inflection points warrant it.\n\
             3. Organize concise, concrete advice into: (a) Urgent decisions/threats, (b) City & worker micro, (c) Research & civics timing, (d) Diplomacy & trade checks.\n\
             4. Use `annotate_map` / `focus_camera` to point out key tiles on the live map when helpful."
                .to_string()
        }
        "opening_analysis" => {
            "Analyze Turn 0 for the player:\n\
             1. Call `get_turn_brief` and `inspect_map(mode='region', radius=4)` centered on the starting units, plus `inspect_research(mode='available')`.\n\
             2. Evaluate settling in place vs moving 1 tile (fresh water, plains-hill 2-hammer capital, food resources, coast, forest chops).\n\
             3. Recommend the opening 15-turn build order (Worker-first vs Work Boat vs Warrior) and first 2–3 techs, and mark the recommended capital spot with `annotate_map`."
                .to_string()
        }
        "war_room" => {
            let target = args.get("target").and_then(|v| v.as_str()).unwrap_or("current enemy");
            format!(
                "Prepare a concise tactical war room briefing focused on: {}.\n\
                 1. Call `get_turn_brief`, `inspect_map(mode='threats')`, `inspect_empire(scope='units', filter='military')`, and `inspect_diplomacy`.\n\
                 2. For key engagements, call `simulate_or_query(kind='combat_odds')` and `simulate_or_query(kind='path')`.\n\
                 3. Recommend attack order (siege/collateral first, promotions, terrain defense) and highlight key target/chokepoint tiles on the map.",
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
        "list_setup_options" => {
            let mod_name = state.effective_mod(args.get("mod").and_then(|v| v.as_str()));
            let cat_slice = args.get("category").and_then(|v| v.as_str());
            let map_script = args.get("map_script").and_then(|v| v.as_str());
            let refresh = args.get("refresh").and_then(|v| v.as_bool()).unwrap_or(false);

            // If oc4core is already running on the same mod and user wants live saves/maps, prefer catalog.dump
            let catalog = if !refresh {
                state.catalog.get_catalog(mod_name, false).await?
            } else {
                state.catalog.get_catalog(mod_name, true).await?
            };
            text_reply(slice_setup_catalog(&catalog, cat_slice, map_script))
        }

        "validate_game_config" => {
            let mod_name = state.effective_mod(args.get("mod").and_then(|v| v.as_str()));
            let cfg = args
                .get("config")
                .ok_or_else(|| anyhow!("missing required 'config' object"))?;
            let catalog = state.catalog.get_catalog(mod_name, false).await?;
            let mut res = state.catalog.validate_config(&catalog, cfg);
            // Also cross-check live with GameSession::checkNewGame if oc4core is running on the same mod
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
            let mod_name = state.effective_mod(args.get("mod").and_then(|v| v.as_str()));
            let cfg = args
                .get("config")
                .ok_or_else(|| anyhow!("missing required 'config' object"))?;
            let headless = args.get("headless").and_then(|v| v.as_bool()).unwrap_or(false);

            // Validate first!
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
                Ok(raw) => state.enrich_turn_brief(raw, mod_folder, None).await,
                Err(_) => Value::Null,
            };
            text_reply(json!({
                "ok": true,
                "session": st,
                "turn_brief": brief
            }))
        }

        "manage_save" => {
            let action = args
                .get("action")
                .and_then(|v| v.as_str())
                .ok_or_else(|| anyhow!("missing 'action'"))?;
            match action {
                "list" => {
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
                    let mod_name = state.effective_mod(args.get("mod").and_then(|v| v.as_str()));
                    let cat = state.catalog.get_catalog(mod_name, false).await?;
                    text_reply(json!({ "saves": cat["saves"] }))
                }
                "save" => {
                    let path = args.get("path").and_then(|v| v.as_str()).unwrap_or("");
                    let res = state
                        .bridge
                        .call("session.save", json!({ "path": path }))
                        .await?;
                    text_reply(res)
                }
                "load" => {
                    let path_str = args
                        .get("path")
                        .and_then(|v| v.as_str())
                        .ok_or_else(|| anyhow!("'path' is required for action='load'"))?;
                    let headless = args.get("headless").and_then(|v| v.as_bool()).unwrap_or(false);
                    let mod_name = state.effective_mod(args.get("mod").and_then(|v| v.as_str()));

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
                _ => Err(anyhow!("unknown manage_save action '{}'", action)),
            }
        }

        "get_session_status" => {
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

        "wait_for_turn" => {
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

        "get_turn_brief" => {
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

        "inspect_empire" => {
            let detail = args
                .get("detail")
                .and_then(|v| v.as_str())
                .unwrap_or("summary")
                .to_string();
            let res = state
                .bridge
                .call("game.empire", state.with_visibility(args))
                .await?;
            if detail == "summary" {
                if let Some(tsv) = format_empire_summary_tsv(&res) {
                    return Ok(json!({
                        "content": [{ "type": "text", "text": tsv }]
                    }));
                }
            }
            text_reply(res)
        }

        "inspect_research" => {
            let res = state
                .bridge
                .call("game.research", state.with_visibility(args))
                .await?;
            text_reply(res)
        }

        "inspect_diplomacy" => {
            let res = state
                .bridge
                .call("game.diplomacy", state.with_visibility(args))
                .await?;
            text_reply(res)
        }

        "inspect_map" => {
            let mode = args
                .get("mode")
                .and_then(|v| v.as_str())
                .unwrap_or("region")
                .to_string();
            let res = state
                .bridge
                .call("game.map", state.with_visibility(args))
                .await?;
            if mode == "region" || mode == "city_cross" {
                Ok(json!({
                    "content": [{ "type": "text", "text": format_map_text(&res) }]
                }))
            } else {
                text_reply(res)
            }
        }

        "simulate_or_query" => {
            let res = state
                .bridge
                .call("game.simulate", state.with_visibility(args))
                .await?;
            text_reply(res)
        }

        "annotate_map" => {
            let res = state.bridge.call("ui.annotate_map", args).await?;
            text_reply(res)
        }

        "focus_camera" => {
            let res = state.bridge.call("ui.focus_camera", args).await?;
            text_reply(res)
        }

        "manage_turn_plan" => {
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
                _ => Err(anyhow!("unknown manage_turn_plan action '{}'", action)),
            }
        }

        "execute_orders" => {
            let dry_run = args.get("dry_run").and_then(|v| v.as_bool()).unwrap_or(false);
            if !dry_run && state.current_mode().await != AgentMode::Copilot {
                return text_reply(json!({
                    "ok": false,
                    "error": "ADVISOR_MODE_READ_ONLY",
                    "message": "Server is in advisor (read-only) mode. Pass dry_run=true or enable copilot mode."
                }));
            }
            let wait_next = args
                .get("wait_next_turn")
                .and_then(|v| v.as_bool())
                .unwrap_or(false);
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

            let mut res = state.bridge.call("game.execute_orders", args).await?;
            if res.get("mutated").and_then(|v| v.as_bool()) == Some(true) {
                *state.brief_cache.write().await = None;
            }

            if wait_next && !dry_run && res.get("ok").and_then(|v| v.as_bool()) == Some(true) {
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
                    let next_brief = match state
                        .bridge
                        .call("game.turn_brief", state.with_visibility(json!({})))
                        .await
                    {
                        Ok(raw) => Some(state.enrich_turn_brief(raw, &mod_folder, None).await),
                        Err(_) => None,
                    };
                    if let Some(obj) = res.as_object_mut() {
                        obj.insert("next_session".into(), st);
                        if let Some(nb) = next_brief {
                            obj.insert("next_turn_brief".into(), nb);
                        }
                    }
                }
            }
            text_reply(res)
        }

        _ => Err(anyhow!("unknown tool: {}", name)),
    }
}
