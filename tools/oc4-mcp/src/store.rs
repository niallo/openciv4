use anyhow::Result;
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct TurnPlan {
    pub game_key: String,
    pub strategy_summary: String,
    #[serde(default)]
    pub goals: Vec<String>,
    #[serde(default)]
    pub reminders: Vec<TurnReminder>,
    #[serde(default)]
    pub notes: Vec<String>,
    pub updated_turn: Option<i64>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct TurnReminder {
    pub turn: i64,
    pub note: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct TurnSnapshot {
    pub turn: i64,
    pub gold: i64,
    pub gpt: i64,
    pub score: i64,
    pub cities: i64,
    pub pop: i64,
    pub units: i64,
    pub research: Option<String>,
    pub civics: Vec<String>,
    pub state_religion: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct SavedRuntimeConfig {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub oc4core: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub civ4: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub default_mod: Option<String>,
    #[serde(default, skip_serializing_if = "std::collections::HashMap::is_empty")]
    pub mod_bins: std::collections::HashMap<String, String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct GameMemory {
    pub plan: TurnPlan,
    #[serde(default)]
    pub history: BTreeMap<i64, TurnSnapshot>,
}

#[derive(Debug, Clone)]
pub struct LocalStore {
    root: PathBuf,
}

impl LocalStore {
    pub fn new(root: PathBuf) -> Self {
        let _ = fs::create_dir_all(&root);
        Self { root }
    }

    pub fn catalogs_dir(&self) -> PathBuf {
        let dir = self.root.join("catalogs");
        let _ = fs::create_dir_all(&dir);
        dir
    }

    pub fn games_dir(&self) -> PathBuf {
        let dir = self.root.join("games");
        let _ = fs::create_dir_all(&dir);
        dir
    }

    pub fn runtime_config_path(&self) -> PathBuf {
        self.root.join("config.json")
    }

    pub fn load_runtime_config(&self) -> SavedRuntimeConfig {
        if let Ok(txt) = fs::read_to_string(self.runtime_config_path()) {
            if let Ok(cfg) = serde_json::from_str::<SavedRuntimeConfig>(&txt) {
                return cfg;
            }
        }
        SavedRuntimeConfig::default()
    }

    pub fn save_runtime_config(&self, cfg: &SavedRuntimeConfig) -> Result<()> {
        write_atomic(&self.runtime_config_path(), &serde_json::to_vec_pretty(cfg)?)
    }

    pub fn clear_runtime_config(&self) -> Result<()> {
        let p = self.runtime_config_path();
        if p.exists() {
            fs::remove_file(p)?;
        }
        Ok(())
    }

    pub fn game_key(mod_folder: &str, map_seed: i64, civ: &str, leader: &str) -> String {
        let raw = format!(
            "{}_{}_{}_{}",
            if mod_folder.is_empty() {
                "vanilla"
            } else {
                mod_folder
            },
            map_seed,
            civ,
            leader
        );
        raw.chars()
            .map(|c| {
                if c.is_ascii_alphanumeric() || c == '_' || c == '-' {
                    c
                } else {
                    '_'
                }
            })
            .collect()
    }

    fn game_file(&self, key: &str) -> PathBuf {
        self.games_dir().join(format!("{}.json", key))
    }

    pub fn load_game(&self, key: &str) -> GameMemory {
        let p = self.game_file(key);
        if let Ok(txt) = fs::read_to_string(&p) {
            if let Ok(mem) = serde_json::from_str::<GameMemory>(&txt) {
                return mem;
            }
        }
        let mut mem = GameMemory::default();
        mem.plan.game_key = key.to_string();
        mem
    }

    pub fn save_game(&self, key: &str, mem: &GameMemory) -> Result<()> {
        let p = self.game_file(key);
        write_atomic(&p, &serde_json::to_vec_pretty(mem)?)
    }

    pub fn record_snapshot_from_brief(&self, key: &str, brief: &Value) -> Option<Value> {
        let turn = brief.get("turn")?.as_i64()?;
        let snap = TurnSnapshot {
            turn,
            gold: brief
                .pointer("/economy/gold")
                .and_then(|v| v.as_i64())
                .unwrap_or(0),
            gpt: brief
                .pointer("/economy/gpt")
                .and_then(|v| v.as_i64())
                .unwrap_or(0),
            score: brief
                .pointer("/player/score")
                .and_then(|v| v.as_i64())
                .unwrap_or(0),
            cities: brief
                .pointer("/player/cities")
                .and_then(|v| v.as_i64())
                .unwrap_or(0),
            pop: brief
                .pointer("/player/pop")
                .and_then(|v| v.as_i64())
                .unwrap_or(0),
            units: brief
                .pointer("/player/units")
                .and_then(|v| v.as_i64())
                .unwrap_or(0),
            research: brief
                .pointer("/research/type")
                .and_then(|v| v.as_str())
                .map(|s| s.to_string()),
            civics: brief
                .get("civics")
                .and_then(|v| v.as_array())
                .map(|arr| {
                    arr.iter()
                        .filter_map(|x| x.as_str().map(|s| s.to_string()))
                        .collect()
                })
                .unwrap_or_default(),
            state_religion: brief
                .get("state_religion")
                .and_then(|v| v.as_str())
                .map(|s| s.to_string()),
        };

        let mut mem = self.load_game(key);
        let prev = mem
            .history
            .range(..turn)
            .next_back()
            .map(|(_, s)| s.clone());

        mem.history.insert(turn, snap.clone());
        // Keep last 120 turns bounded
        while mem.history.len() > 120 {
            if let Some(&oldest) = mem.history.keys().next() {
                mem.history.remove(&oldest);
            }
        }
        let _ = self.save_game(key, &mem);

        prev.map(|p| compute_delta(&p, &snap))
    }

    pub fn delta_since(&self, key: &str, since_turn: i64, current: &TurnSnapshot) -> Option<Value> {
        let mem = self.load_game(key);
        let base = mem
            .history
            .get(&since_turn)
            .or_else(|| mem.history.range(..=since_turn).next_back().map(|(_, s)| s))?;
        Some(compute_delta(base, current))
    }

    pub fn due_reminders(&self, key: &str, turn: i64) -> Vec<TurnReminder> {
        let mem = self.load_game(key);
        mem.plan
            .reminders
            .into_iter()
            .filter(|r| r.turn <= turn)
            .collect()
    }
}

pub fn compute_delta(prev: &TurnSnapshot, cur: &TurnSnapshot) -> Value {
    let mut obj = serde_json::Map::new();
    obj.insert("from_turn".into(), prev.turn.into());
    obj.insert("to_turn".into(), cur.turn.into());
    if cur.gold != prev.gold {
        obj.insert("gold_delta".into(), (cur.gold - prev.gold).into());
    }
    if cur.gpt != prev.gpt {
        obj.insert("gpt_delta".into(), (cur.gpt - prev.gpt).into());
    }
    if cur.score != prev.score {
        obj.insert("score_delta".into(), (cur.score - prev.score).into());
    }
    if cur.cities != prev.cities {
        obj.insert("cities_delta".into(), (cur.cities - prev.cities).into());
    }
    if cur.pop != prev.pop {
        obj.insert("pop_delta".into(), (cur.pop - prev.pop).into());
    }
    if cur.units != prev.units {
        obj.insert("units_delta".into(), (cur.units - prev.units).into());
    }
    if cur.research != prev.research {
        obj.insert(
            "research_changed".into(),
            serde_json::json!({"from": prev.research, "to": cur.research}),
        );
    }
    if cur.state_religion != prev.state_religion {
        obj.insert(
            "religion_changed".into(),
            serde_json::json!({"from": prev.state_religion, "to": cur.state_religion}),
        );
    }
    Value::Object(obj)
}

pub fn write_atomic(path: &Path, bytes: &[u8]) -> Result<()> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    let tmp = path.with_extension("json.tmp");
    fs::write(&tmp, bytes)?;
    fs::rename(&tmp, path)?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_compute_delta() {
        let prev = TurnSnapshot {
            turn: 10,
            gold: 20,
            gpt: 2,
            score: 100,
            cities: 1,
            pop: 2,
            units: 3,
            research: Some("TECH_HUNTING".into()),
            civics: vec![],
            state_religion: None,
        };
        let cur = TurnSnapshot {
            turn: 11,
            gold: 25,
            gpt: 2,
            score: 112,
            cities: 2,
            pop: 3,
            units: 3,
            research: Some("TECH_ARCHERY".into()),
            civics: vec![],
            state_religion: None,
        };
        let d = compute_delta(&prev, &cur);
        assert_eq!(d["gold_delta"], 5);
        assert_eq!(d["cities_delta"], 1);
        assert_eq!(d["research_changed"]["to"], "TECH_ARCHERY");
        assert!(d.get("gpt_delta").is_none());
    }
}
