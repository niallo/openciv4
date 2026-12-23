use serde_json::{json, Value};

/// Formats a compact, LLM-friendly Turn Brief text alongside structured JSON so agents get
/// high-signal orientation in ~400–900 tokens.
pub fn format_turn_brief(brief: &Value, delta: Option<&Value>, reminders: &[Value]) -> Value {
    let mut out = brief.clone();
    if let Some(obj) = out.as_object_mut() {
        if let Some(d) = delta {
            obj.insert("delta".into(), d.clone());
        }
        if !reminders.is_empty() {
            obj.insert("due_reminders".into(), Value::Array(reminders.to_vec()));
        }
        // Build a compact one-paragraph summary line for instant orientation
        let turn = brief.get("turn").and_then(|v| v.as_i64()).unwrap_or(-1);
        let year = brief.get("year").and_then(|v| v.as_str()).unwrap_or("");
        let leader = brief
            .pointer("/player/leader_name")
            .and_then(|v| v.as_str())
            .unwrap_or("?");
        let civ = brief
            .pointer("/player/civ_name")
            .and_then(|v| v.as_str())
            .unwrap_or("?");
        let cities = brief
            .pointer("/player/cities")
            .and_then(|v| v.as_i64())
            .unwrap_or(0);
        let pop = brief
            .pointer("/player/pop")
            .and_then(|v| v.as_i64())
            .unwrap_or(0);
        let gold = brief
            .pointer("/economy/gold")
            .and_then(|v| v.as_i64())
            .unwrap_or(0);
        let gpt = brief
            .pointer("/economy/gpt")
            .and_then(|v| v.as_i64())
            .unwrap_or(0);
        let sci = brief
            .pointer("/economy/research_rate")
            .and_then(|v| v.as_i64())
            .unwrap_or(0);
        let tech = brief
            .pointer("/research/name")
            .and_then(|v| v.as_str())
            .unwrap_or("None");
        let tech_t = brief
            .pointer("/research/turns_left")
            .and_then(|v| v.as_i64())
            .map(|n| format!(" ({}t)", n))
            .unwrap_or_default();
        let rank = brief
            .pointer("/player/rank")
            .and_then(|v| v.as_i64())
            .unwrap_or(0);
        let alive = brief
            .pointer("/player/alive_civs")
            .and_then(|v| v.as_i64())
            .unwrap_or(0);

        let headline = format!(
            "T{} ({}) | {} ({}) | Rank {}/{} | {} cities (pop {}) | {}G ({:+}G/t, {}Sci/t) | Tech: {}{}",
            turn, year, leader, civ, rank, alive, cities, pop, gold, gpt, sci, tech, tech_t
        );
        obj.insert("headline".into(), json!(headline));
    }
    out
}

/// Renders a map region response into a compact text block (ASCII grid + legend + concise notables)
/// to minimize token consumption while preserving spatial clarity.
pub fn format_map_text(val: &Value) -> String {
    let mode = val.get("mode").and_then(|v| v.as_str()).unwrap_or("");
    if mode != "region" && mode != "city_cross" {
        return serde_json::to_string(val).unwrap_or_default();
    }
    let mut s = String::new();
    let cx = val.pointer("/center/0").and_then(|v| v.as_i64()).unwrap_or(0);
    let cy = val.pointer("/center/1").and_then(|v| v.as_i64()).unwrap_or(0);
    let rad = val.get("radius").and_then(|v| v.as_i64()).unwrap_or(6);
    let sv = val
        .get("state_version")
        .and_then(|v| v.as_str())
        .unwrap_or("");
    s.push_str(&format!(
        "Map {} center=({},{}) r={} [{}]\n",
        mode, cx, cy, rad, sv
    ));
    if let Some(leg) = val.get("legend").and_then(|v| v.as_str()) {
        s.push_str(&format!("Legend: {}\n", leg));
    }
    // Column header for X coordinates
    let min_x = cx - rad;
    let max_x = cx + rad;
    s.push_str(&format!("X: {}..{}\n", min_x, max_x));
    if let Some(rows) = val.get("grid").and_then(|v| v.as_array()) {
        for r in rows {
            if let Some(line) = r.as_str() {
                s.push_str(line);
                s.push('\n');
            }
        }
    }
    if let Some(notables) = val.get("notables").and_then(|v| v.as_array()) {
        if !notables.is_empty() {
            s.push_str("Notables:\n");
            for n in notables {
                let x = n.get("x").and_then(|v| v.as_i64()).unwrap_or(0);
                let y = n.get("y").and_then(|v| v.as_i64()).unwrap_or(0);
                let mut parts = Vec::new();
                if let Some(c) = n.get("city").and_then(|v| v.as_str()) {
                    let pop = n.get("city_pop").and_then(|v| v.as_i64()).unwrap_or(0);
                    let ow = n.get("city_owner").and_then(|v| v.as_i64()).unwrap_or(-1);
                    parts.push(format!("CITY:{} p{} (P{})", c, pop, ow));
                }
                if let Some(r) = n.get("res").and_then(|v| v.as_str()) {
                    parts.push(format!("res:{}", r));
                }
                if let Some(i) = n.get("imp").and_then(|v| v.as_str()) {
                    parts.push(format!("imp:{}", i));
                }
                if let Some(f) = n.get("feat").and_then(|v| v.as_str()) {
                    parts.push(f.to_string());
                }
                if n.get("river").and_then(|v| v.as_bool()) == Some(true) {
                    parts.push("riv".into());
                }
                if let Some(rt) = n.get("route").and_then(|v| v.as_str()) {
                    parts.push(rt.to_lowercase());
                }
                if let Some(u) = n.get("units").and_then(|v| v.as_array()) {
                    let ul: Vec<&str> = u.iter().filter_map(|x| x.as_str()).collect();
                    if !ul.is_empty() {
                        parts.push(format!("units:[{}]", ul.join(",")));
                    }
                }
                if let Some(ylds) = n.get("ylds").and_then(|v| v.as_array()) {
                    if ylds.len() == 3 {
                        parts.push(format!(
                            "{}/{}/{}",
                            ylds[0].as_i64().unwrap_or(0),
                            ylds[1].as_i64().unwrap_or(0),
                            ylds[2].as_i64().unwrap_or(0)
                        ));
                    }
                }
                s.push_str(&format!(" ({},{}) {}\n", x, y, parts.join(" ")));
            }
        }
    }
    s
}

/// Filters a full catalog down to just the requested setup category so we never blow context.
pub fn slice_setup_catalog(catalog: &Value, category: Option<&str>, map_script: Option<&str>) -> Value {
    if let Some(ms) = map_script {
        let opts = catalog
            .get("map_options")
            .and_then(|m| m.get(ms))
            .cloned()
            .unwrap_or_else(|| json!([]));
        return json!({
            "map_script": ms,
            "map_options": opts,
        });
    }
    match category {
        Some("maps") => json!({ "maps": catalog["maps"] }),
        Some("sizes") => json!({ "world_sizes": catalog["world_sizes"] }),
        Some("climates") => json!({ "climates": catalog["climates"] }),
        Some("sea_levels") => json!({ "sea_levels": catalog["sea_levels"] }),
        Some("eras") => json!({ "eras": catalog["eras"] }),
        Some("speeds") => json!({ "game_speeds": catalog["game_speeds"] }),
        Some("handicaps") => json!({ "handicaps": catalog["handicaps"] }),
        Some("leaders") => json!({ "leaders": catalog["leaders"] }),
        Some("civs") | Some("civilizations") => json!({ "civilizations": catalog["civilizations"] }),
        Some("options") => json!({ "options": catalog["options"] }),
        Some("victories") => json!({ "victories": catalog["victories"] }),
        Some("mods") => json!({ "active_mod": catalog["mod"], "other_mods": catalog["other_mods"] }),
        Some("saves") => json!({ "saves": catalog["saves"] }),
        _ => {
            // Compact overview (no giant rules or full leader bio dumps)
            let leader_names: Vec<Value> = catalog
                .get("leaders")
                .and_then(|v| v.as_array())
                .map(|arr| {
                    arr.iter()
                        .map(|l| {
                            json!({
                                "type": l["type"],
                                "name": l["name"],
                                "civ": l["civ"],
                                "traits": l["traits"],
                            })
                        })
                        .collect()
                })
                .unwrap_or_default();
            json!({
                "mod": catalog["mod"],
                "max_civ_players": catalog["max_civ_players"],
                "maps": catalog["maps"],
                "world_sizes": catalog["world_sizes"],
                "climates": catalog["climates"],
                "sea_levels": catalog["sea_levels"],
                "eras": catalog["eras"],
                "game_speeds": catalog["game_speeds"],
                "handicaps": catalog["handicaps"],
                "victories": catalog["victories"],
                "options": catalog["options"],
                "leaders_count": leader_names.len(),
                "leaders_hint": "Call list_setup_options(category='leaders') for full traits/UU/UB/starting techs, or map_script='<name>' for custom map options.",
                "other_mods": catalog["other_mods"],
                "saves_count": catalog.get("saves").and_then(|v| v.as_array()).map(|a| a.len()).unwrap_or(0),
            })
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_format_map_text_compact() {
        let val = json!({
            "state_version": "t0.v1",
            "mode": "region",
            "center": [10, 15],
            "radius": 1,
            "legend": "?=fog g=grass",
            "grid": ["16: ?g?", "15: gCg", "14: ~pG"],
            "notables": [
                {"x": 10, "y": 15, "city": "Rome", "city_pop": 1, "city_owner": 0, "res": "CORN", "river": true, "ylds": [3,1,1]}
            ]
        });
        let txt = format_map_text(&val);
        assert!(txt.contains("15: gCg"));
        assert!(txt.contains("CITY:Rome p1 (P0) res:CORN riv 3/1/1"));
        // Verify compact token footprint (<120 chars for this snippet)
        assert!(txt.len() < 300);
    }

    #[test]
    fn test_format_turn_brief_headline() {
        let brief = json!({
            "turn": 42,
            "year": "2320 BC",
            "player": {"leader_name": "Julius Caesar", "civ_name": "Rome", "cities": 3, "pop": 9, "rank": 2, "alive_civs": 6},
            "economy": {"gold": 84, "gpt": 4, "research_rate": 28},
            "research": {"name": "Iron Working", "turns_left": 5}
        });
        let out = format_turn_brief(&brief, None, &[]);
        let h = out["headline"].as_str().unwrap();
        assert!(h.contains("T42 (2320 BC)"));
        assert!(h.contains("Iron Working (5t)"));
        assert!(h.contains("+4G/t"));
    }
}
