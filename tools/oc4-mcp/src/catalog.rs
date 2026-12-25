use crate::discovery::RuntimeConfig;
use crate::store::{write_atomic, LocalStore};
use anyhow::{anyhow, Context, Result};
use serde_json::{json, Value};
use std::collections::HashSet;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::{Arc, RwLock};
use tokio::process::Command;

#[derive(Debug, Clone)]
pub struct CatalogManager {
    config: Arc<RwLock<RuntimeConfig>>,
    store: LocalStore,
}

impl CatalogManager {
    pub fn new(config: Arc<RwLock<RuntimeConfig>>, store: LocalStore) -> Self {
        Self { config, store }
    }

    fn cache_path(&self, mod_name: Option<&str>) -> PathBuf {
        let key = mod_name
            .filter(|s| !s.is_empty())
            .unwrap_or("vanilla")
            .chars()
            .map(|c| {
                if c.is_ascii_alphanumeric() || c == '_' || c == '-' {
                    c
                } else {
                    '_'
                }
            })
            .collect::<String>();
        self.store.catalogs_dir().join(format!("{}.json", key))
    }

    pub async fn get_catalog(
        &self,
        mod_name: Option<&str>,
        oc4core_override: Option<&Path>,
        refresh: bool,
    ) -> Result<Value> {
        let cache = self.cache_path(mod_name);
        if !refresh {
            if let Ok(txt) = fs::read_to_string(&cache) {
                if let Ok(val) = serde_json::from_str::<Value>(&txt) {
                    return Ok(val);
                }
            }
        }

        let cfg = self.config.read().unwrap().clone();
        let oc4core = oc4core_override
            .map(|p| p.to_path_buf())
            .or_else(|| cfg.resolve_oc4core(mod_name))
            .ok_or_else(|| anyhow!("oc4core binary not found; configure it with civ4_setup(action='configure') or pass --oc4core"))?;
        let civ4 = cfg
            .resolve_civ4()
            .ok_or_else(|| anyhow!("Civ4 Beyond the Sword folder not found; configure it with civ4_setup(action='configure') or pass --civ4"))?;

        let tmp = cache.with_extension("dump.json");
        let mut cmd = Command::new(&oc4core);
        cmd.env("OC4_DOCUMENTS", &cfg.documents_dir);
        cmd.arg("--civ4").arg(&civ4);
        if let Some(m) = mod_name.filter(|s| !s.is_empty()) {
            cmd.arg("--mod").arg(m);
        }
        cmd.arg("--dump-catalog").arg(&tmp);
        cmd.arg("--no-control");

        let out = cmd
            .output()
            .await
            .with_context(|| format!("failed to run {} --dump-catalog", oc4core.display()))?;
        if !out.status.success() {
            let stderr = String::from_utf8_lossy(&out.stderr);
            let stdout = String::from_utf8_lossy(&out.stdout);
            return Err(anyhow!(
                "oc4core --dump-catalog failed ({}): {} {}",
                out.status,
                stderr.trim(),
                stdout.lines().last().unwrap_or("")
            ));
        }

        let raw = fs::read(&tmp)
            .with_context(|| format!("catalog file not created at {}", tmp.display()))?;
        let val: Value = serde_json::from_slice(&raw)?;
        let _ = write_atomic(&cache, &raw);
        let _ = fs::remove_file(&tmp);
        Ok(val)
    }

    pub fn validate_config(&self, catalog: &Value, cfg: &Value) -> Value {
        let mut errors = Vec::new();
        let mut resolved = serde_json::Map::new();

        let map = cfg
            .get("map_script")
            .or_else(|| cfg.get("map"))
            .and_then(|v| v.as_str())
            .unwrap_or("Continents");
        resolved.insert("map_script".into(), json!(map));
        if let Some(maps) = catalog.get("maps").and_then(|v| v.as_array()) {
            let known: HashSet<String> = maps
                .iter()
                .filter_map(|v| v.as_str().map(|s| s.to_lowercase()))
                .collect();
            if !known.is_empty() && !known.contains(&map.to_lowercase()) && !map.to_lowercase().ends_with("wbsave") {
                errors.push(format!("unknown map_script '{}'", map));
            }
        }

        let check_enum = |field: &str,
                          alt: Option<&str>,
                          prefix: &str,
                          cat_key: &str,
                          default_val: &str,
                          errors: &mut Vec<String>,
                          resolved: &mut serde_json::Map<String, Value>| {
            let raw = cfg
                .get(field)
                .or_else(|| alt.and_then(|a| cfg.get(a)))
                .and_then(|v| v.as_str());
            let norm = match raw {
                Some(s) if !s.trim().is_empty() => normalize_type(s, prefix),
                _ => default_val.to_string(),
            };
            resolved.insert(field.into(), json!(norm));
            if let Some(list) = catalog.get(cat_key).and_then(|v| v.as_array()) {
                let known: HashSet<&str> = list
                    .iter()
                    .filter_map(|e| e.get("type").and_then(|t| t.as_str()))
                    .collect();
                if !known.is_empty() && !known.contains(norm.as_str()) {
                    errors.push(format!("unknown {} '{}'", field, norm));
                }
            }
        };

        check_enum("world_size", Some("size"), "WORLDSIZE_", "world_sizes", "WORLDSIZE_SMALL", &mut errors, &mut resolved);
        check_enum("climate", None, "CLIMATE_", "climates", "CLIMATE_TEMPERATE", &mut errors, &mut resolved);
        check_enum("sea_level", Some("sea"), "SEALEVEL_", "sea_levels", "SEALEVEL_MEDIUM", &mut errors, &mut resolved);
        check_enum("era", None, "ERA_", "eras", "ERA_ANCIENT", &mut errors, &mut resolved);
        check_enum("game_speed", Some("speed"), "GAMESPEED_", "game_speeds", "GAMESPEED_NORMAL", &mut errors, &mut resolved);
        check_enum("handicap", Some("difficulty"), "HANDICAP_", "handicaps", "HANDICAP_NOBLE", &mut errors, &mut resolved);

        // Optional civ / leader check + leader-belongs-to-civ check (unless LEAD_ANY_CIV)
        let civ = cfg
            .get("civilization")
            .or_else(|| cfg.get("civ"))
            .and_then(|v| v.as_str())
            .filter(|s| !s.trim().is_empty())
            .map(|s| normalize_type(s, "CIVILIZATION_"));
        let leader = cfg
            .get("leader")
            .and_then(|v| v.as_str())
            .filter(|s| !s.trim().is_empty())
            .map(|s| normalize_type(s, "LEADER_"));

        let lead_any = cfg
            .get("options")
            .map(|o| {
                if let Some(m) = o.as_object() {
                    m.iter().any(|(k, v)| {
                        normalize_type(k, "GAMEOPTION_") == "GAMEOPTION_LEAD_ANY_CIV"
                            && v.as_bool() == Some(true)
                    })
                } else if let Some(a) = o.as_array() {
                    a.iter().any(|x| {
                        x.as_str()
                            .map(|s| normalize_type(s, "GAMEOPTION_") == "GAMEOPTION_LEAD_ANY_CIV")
                            .unwrap_or(false)
                    })
                } else {
                    false
                }
            })
            .unwrap_or(false);

        if let Some(ref c) = civ {
            resolved.insert("civilization".into(), json!(c));
            if let Some(list) = catalog.get("civilizations").and_then(|v| v.as_array()) {
                if !list.iter().any(|e| e.get("type").and_then(|t| t.as_str()) == Some(c.as_str())) {
                    errors.push(format!("unknown or non-playable civilization '{}'", c));
                }
            }
        }
        if let Some(ref l) = leader {
            resolved.insert("leader".into(), json!(l));
            if let Some(list) = catalog.get("leaders").and_then(|v| v.as_array()) {
                let matched: Vec<&Value> = list
                    .iter()
                    .filter(|e| e.get("type").and_then(|t| t.as_str()) == Some(l.as_str()))
                    .collect();
                if matched.is_empty() {
                    errors.push(format!("unknown leader '{}'", l));
                } else if let Some(ref c) = civ {
                    if !lead_any && !matched.iter().any(|e| e.get("civ").and_then(|x| x.as_str()) == Some(c.as_str())) {
                        errors.push(format!(
                            "leader '{}' does not belong to '{}' (enable GAMEOPTION_LEAD_ANY_CIV or match civ)",
                            l, c
                        ));
                    }
                } else if matched.len() == 1 {
                    if let Some(auto_civ) = matched[0].get("civ").and_then(|x| x.as_str()) {
                        resolved.insert("civilization".into(), json!(auto_civ));
                    }
                }
            }
        }

        // Check options
        if let Some(opts) = cfg.get("options") {
            let known: HashSet<&str> = catalog
                .get("options")
                .and_then(|v| v.as_array())
                .map(|arr| {
                    arr.iter()
                        .filter_map(|e| e.get("type").and_then(|t| t.as_str()))
                        .collect()
                })
                .unwrap_or_default();
            if !known.is_empty() {
                if let Some(obj) = opts.as_object() {
                    for k in obj.keys() {
                        let norm = normalize_type(k, "GAMEOPTION_");
                        if !known.contains(norm.as_str()) {
                            errors.push(format!("unknown game option '{}'", norm));
                        }
                    }
                } else if let Some(arr) = opts.as_array() {
                    for x in arr {
                        if let Some(k) = x.as_str() {
                            let norm = normalize_type(k, "GAMEOPTION_");
                            if !known.contains(norm.as_str()) {
                                errors.push(format!("unknown game option '{}'", norm));
                            }
                        }
                    }
                }
            }
        }

        // Check victories
        if let Some(vics) = cfg.get("victories").and_then(|v| v.as_array()) {
            let known: HashSet<&str> = catalog
                .get("victories")
                .and_then(|v| v.as_array())
                .map(|arr| {
                    arr.iter()
                        .filter_map(|e| e.get("type").and_then(|t| t.as_str()))
                        .collect()
                })
                .unwrap_or_default();
            if !known.is_empty() {
                for v in vics {
                    if let Some(s) = v.as_str() {
                        if s.eq_ignore_ascii_case("NONE") {
                            continue;
                        }
                        let norm = normalize_type(s, "VICTORY_");
                        if !known.contains(norm.as_str()) {
                            errors.push(format!("unknown victory '{}'", norm));
                        }
                    }
                }
            }
        }

        // Check map_options bounds if catalog knows this map's options
        if let Some(mo) = cfg
            .get("map_options")
            .or_else(|| cfg.get("mapOptions"))
            .and_then(|v| v.as_object())
        {
            if let Some(script_opts) = catalog
                .get("map_options")
                .and_then(|v| v.get(map))
                .and_then(|v| v.as_array())
            {
                for (k, v) in mo {
                    match (k.parse::<usize>(), v.as_i64()) {
                        (Ok(idx), Some(val)) => {
                            if idx >= script_opts.len() {
                                errors.push(format!("map option {} out of range for {}", idx, map));
                            } else if let Some(vals) =
                                script_opts[idx].get("values").and_then(|x| x.as_array())
                            {
                                if val < 0 || (val as usize) >= vals.len() {
                                    errors.push(format!(
                                        "map option {} value {} out of range (0..{})",
                                        idx,
                                        val,
                                        vals.len()
                                    ));
                                }
                            }
                        }
                        _ => errors.push(format!("invalid map option '{}={}'", k, v)),
                    }
                }
            }
        }

        // Check players count
        if let Some(players) = cfg.get("players").and_then(|v| v.as_i64()) {
            let max_p = catalog
                .get("max_civ_players")
                .and_then(|v| v.as_i64())
                .unwrap_or(18);
            if players < 2 || players > max_p {
                errors.push(format!("players {} must be between 2 and {}", players, max_p));
            }
            resolved.insert("players".into(), json!(players));
        }

        json!({
            "valid": errors.is_empty(),
            "errors": errors,
            "resolved": Value::Object(resolved),
        })
    }
}

pub fn normalize_type(s: &str, prefix: &str) -> String {
    let u = s.trim().to_ascii_uppercase().replace(' ', "_");
    if u.starts_with(prefix) {
        u
    } else {
        format!("{}{}", prefix, u)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_validate_config_catches_mismatch_and_resolves_civ() {
        let cat = json!({
            "max_civ_players": 18,
            "maps": ["Continents", "Pangaea"],
            "world_sizes": [{"type": "WORLDSIZE_SMALL"}],
            "climates": [{"type": "CLIMATE_TEMPERATE"}],
            "sea_levels": [{"type": "SEALEVEL_MEDIUM"}],
            "eras": [{"type": "ERA_ANCIENT"}],
            "game_speeds": [{"type": "GAMESPEED_NORMAL"}, {"type": "GAMESPEED_EPIC"}],
            "handicaps": [{"type": "HANDICAP_NOBLE"}, {"type": "HANDICAP_MONARCH"}],
            "options": [{"type": "GAMEOPTION_NO_TECH_BROKERING"}],
            "victories": [{"type": "VICTORY_CONQUEST"}],
            "civilizations": [{"type": "CIVILIZATION_ROME"}, {"type": "CIVILIZATION_NETHERLANDS"}],
            "leaders": [
                {"type": "LEADER_JULIUS_CAESAR", "civ": "CIVILIZATION_ROME"},
                {"type": "LEADER_WILLEM_VAN_ORANJE", "civ": "CIVILIZATION_NETHERLANDS"}
            ]
        });
        let tmp = std::env::temp_dir().join("oc4_mcp_test_cat");
        let cfg = Arc::new(RwLock::new(RuntimeConfig {
            oc4core: None,
            civ4: None,
            default_mod: None,
            mod_bins: Default::default(),
            documents_dir: tmp.clone(),
            read_only_locked: false,
            omniscient: false,
        }));
        let mgr = CatalogManager::new(cfg, LocalStore::new(tmp));

        // Good config with short names + auto-resolved civ from leader
        let res = mgr.validate_config(
            &cat,
            &json!({"map": "Pangaea", "speed": "epic", "handicap": "monarch", "leader": "WILLEM_VAN_ORANJE", "options": ["no_tech_brokering"]}),
        );
        assert_eq!(res["valid"], true);
        assert_eq!(res["resolved"]["civilization"], "CIVILIZATION_NETHERLANDS");

        // Mismatched leader & civ
        let bad = mgr.validate_config(
            &cat,
            &json!({"map": "Pangaea", "civ": "ROME", "leader": "WILLEM_VAN_ORANJE"}),
        );
        assert_eq!(bad["valid"], false);
        assert!(!bad["errors"].as_array().unwrap().is_empty());
    }
}
