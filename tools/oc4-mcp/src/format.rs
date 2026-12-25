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

/// Renders a map region response into a compact text block (cropped spaced ASCII grid with aligned
/// X-ruler + dynamic legend + water topology + cover summary + high-signal notables) to minimize
/// token consumption while eliminating BPE column-counting and water-type ambiguity.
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
        if !leg.is_empty() {
            s.push_str(&format!("Legend: {}\n", leg));
        }
    }

    // Parse grid rows to determine exact y-label width for 1:1 column alignment
    let mut parsed_rows: Vec<(String, String)> = Vec::new();
    let mut y_width: usize = 2;
    if let Some(rows) = val.get("grid").and_then(|v| v.as_array()) {
        for r in rows {
            if let Some(line) = r.as_str() {
                if let Some((y_part, cells)) = line.split_once(": ") {
                    let yt = y_part.trim().to_string();
                    y_width = y_width.max(yt.len());
                    parsed_rows.push((yt, cells.to_string()));
                } else {
                    parsed_rows.push((String::new(), line.to_string()));
                }
            }
        }
    }

    // Build X-axis ruler directly aligned above spaced grid columns
    let x_coords: Vec<i64> = val
        .get("x_coords")
        .and_then(|v| v.as_array())
        .map(|arr| arr.iter().filter_map(|v| v.as_i64()).collect())
        .filter(|v: &Vec<i64>| !v.is_empty())
        .unwrap_or_else(|| ((cx - rad)..=(cx + rad)).collect());

    if !x_coords.is_empty() {
        let digits: Vec<String> = x_coords
            .iter()
            .map(|x| format!("{}", x.rem_euclid(10)))
            .collect();
        let x_first = x_coords.first().copied().unwrap_or(0);
        let x_last = x_coords.last().copied().unwrap_or(0);
        // Prefix width matches `{:>y_width}: ` (length y_width + 2)
        let prefix = format!("{:>width$}: ", "X", width = y_width);
        s.push_str(&format!("{}{} ({}..{})\n", prefix, digits.join(" "), x_first, x_last));
    }

    for (yt, cells) in &parsed_rows {
        let spaced: Vec<String> = cells.chars().map(|c| c.to_string()).collect();
        if yt.is_empty() {
            s.push_str(&spaced.join(" "));
        } else {
            s.push_str(&format!("{:>width$}: {}", yt, spaced.join(" "), width = y_width));
        }
        s.push('\n');
    }

    // Fair-play water topology summary (grouped by revealed connected components, salt vs lake)
    if let Some(wb) = val.get("water_bodies").and_then(|v| v.as_array()) {
        if !wb.is_empty() {
            let mut salt_parts = Vec::new();
            let mut lake_coords = Vec::new();
            let mut big_lakes = Vec::new();
            for b in wb {
                let is_lake = b.get("lake").and_then(|v| v.as_bool()) == Some(true);
                let tiles = b.get("tiles").and_then(|v| v.as_i64()).unwrap_or(0);
                let dir = b.get("dir").and_then(|v| v.as_str()).unwrap_or("");
                let fog = b.get("touches_fog").and_then(|v| v.as_bool()) == Some(true);
                if is_lake {
                    if let Some(coords) = b.get("coords").and_then(|v| v.as_array()) {
                        let pts: Vec<String> = coords
                            .iter()
                            .filter_map(|c| {
                                let x = c.get(0)?.as_i64()?;
                                let y = c.get(1)?.as_i64()?;
                                Some(format!("({},{})", x, y))
                            })
                            .collect();
                        if !pts.is_empty() {
                            let tag = if fog {
                                format!("{}[fog]", pts.join("+"))
                            } else {
                                pts.join("+")
                            };
                            lake_coords.push(tag);
                            continue;
                        }
                    }
                    let fog_s = if fog { ",fog" } else { "" };
                    big_lakes.push(format!("{} lake(fresh) ({}t{})", dir, tiles, fog_s));
                } else {
                    let kind = b.get("kind").and_then(|v| v.as_str()).unwrap_or("coast");
                    let x0 = b.pointer("/bbox/0").and_then(|v| v.as_i64()).unwrap_or(0);
                    let y0 = b.pointer("/bbox/1").and_then(|v| v.as_i64()).unwrap_or(0);
                    let x1 = b.pointer("/bbox/2").and_then(|v| v.as_i64()).unwrap_or(0);
                    let y1 = b.pointer("/bbox/3").and_then(|v| v.as_i64()).unwrap_or(0);
                    let fog_s = if fog { ",fog" } else { "" };
                    salt_parts.push(format!(
                        "{} {}(salt) {}..{},{}..{} ({}t{})",
                        dir, kind, x0, x1, y0, y1, tiles, fog_s
                    ));
                }
            }
            let mut w_all = salt_parts;
            w_all.extend(big_lakes);
            if !lake_coords.is_empty() {
                w_all.push(format!("lakes(fresh): {}", lake_coords.join(", ")));
            }
            if !w_all.is_empty() {
                s.push_str(&format!("Water: {}\n", w_all.join("; ")));
            }
        }
    }

    // Compact forest/jungle cover count (replaces noisy bare forest/jungle notable lines)
    if let Some(cov) = val.get("cover").and_then(|v| v.as_object()) {
        let mut cparts = Vec::new();
        if let Some(n) = cov.get("for").and_then(|v| v.as_i64()).filter(|&n| n > 0) {
            cparts.push(format!("forest={}", n));
        }
        if let Some(n) = cov.get("jng").and_then(|v| v.as_i64()).filter(|&n| n > 0) {
            cparts.push(format!("jungle={}", n));
        }
        if !cparts.is_empty() {
            s.push_str(&format!("Cover: {}\n", cparts.join(" ")));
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
                } else if n.get("foreign").and_then(|v| v.as_bool()) == Some(true) {
                    if let Some(ow) = n.get("owner").and_then(|v| v.as_i64()) {
                        parts.push(format!("P{}", ow));
                    }
                }
                if let Some(t) = n.get("terrain").and_then(|v| v.as_str()) {
                    if n.get("water").and_then(|v| v.as_bool()) == Some(true) {
                        if n.get("lake").and_then(|v| v.as_bool()) == Some(true) {
                            parts.push("LAKE(fresh)".into());
                        } else {
                            parts.push(format!("{}(salt)", t));
                        }
                    } else if n.get("peak").and_then(|v| v.as_bool()) == Some(true) {
                        parts.push("PEAK".into());
                    } else if n.get("hills").and_then(|v| v.as_bool()) == Some(true) {
                        parts.push(format!("{}/hill", t));
                    } else {
                        parts.push(t.to_string());
                    }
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
                if n.get("coastal").and_then(|v| v.as_bool()) == Some(true) {
                    parts.push("coastal".into());
                }
                if n.get("fresh_water").and_then(|v| v.as_bool()) == Some(true)
                    && n.get("water").and_then(|v| v.as_bool()) != Some(true)
                {
                    parts.push("fresh".into());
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
                if n.get("worked").and_then(|v| v.as_bool()) == Some(true) {
                    parts.push("*worked".into());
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

/// Compacts a `local_map` bundle (e.g. inside `civ4_brief(include=['local_map'])`) so raw
/// `_tiles`, `grid`, and `notables` are not duplicated alongside the formatted text view.
pub fn format_local_map_compact(val: &Value) -> Value {
    let ascii = format_map_text(val);
    json!({
        "mode": val.get("mode").cloned().unwrap_or(json!("region")),
        "center": val.get("center").cloned().unwrap_or(Value::Null),
        "radius": val.get("radius").cloned().unwrap_or(Value::Null),
        "bounds": val.get("bounds").cloned().unwrap_or(Value::Null),
        "ascii": ascii,
    })
}

/// Formats `inspect_empire(detail="summary")` for cities/units as ultra-compact TSV (~60% fewer tokens).
pub fn format_empire_summary_tsv(val: &Value) -> Option<String> {
    let scope = val.get("scope").and_then(|v| v.as_str())?;
    let turn = val.get("turn").and_then(|v| v.as_i64()).unwrap_or(-1);
    let sv = val.get("state_version").and_then(|v| v.as_str()).unwrap_or("");
    match scope {
        "cities" => {
            let cities = val.get("cities").and_then(|v| v.as_array())?;
            let mut s = format!("Cities T{} [{}] ({} total)\nid|name|xy|pop|grow|F/P/C|hap/hlt|def|build(t)\n", turn, sv, cities.len());
            for c in cities {
                let id = c["id"].as_i64().unwrap_or(0);
                let name = c["name"].as_str().unwrap_or("?");
                let cap = if c["capital"].as_bool() == Some(true) { "*" } else { "" };
                let x = c["x"].as_i64().unwrap_or(0);
                let y = c["y"].as_i64().unwrap_or(0);
                let pop = c["pop"].as_i64().unwrap_or(0);
                let grow = c["grow_turns"].as_i64().map(|n| format!("{}t", n)).unwrap_or_else(|| {
                    let fd = c["food_diff"].as_i64().unwrap_or(0);
                    if fd < 0 { format!("{}F", fd) } else { "-".into() }
                });
                let y0 = c.pointer("/yields/0").and_then(|v| v.as_i64()).unwrap_or(0);
                let y1 = c.pointer("/yields/1").and_then(|v| v.as_i64()).unwrap_or(0);
                let y2 = c.pointer("/yields/2").and_then(|v| v.as_i64()).unwrap_or(0);
                let hap = c["happy_net"].as_i64().unwrap_or(0);
                let hlt = c["health_net"].as_i64().unwrap_or(0);
                let def = c["defense"].as_i64().unwrap_or(0);
                let prod = c["production"].as_str().unwrap_or("IDLE");
                let pt = c["prod_turns"].as_i64().map(|n| format!("({}t)", n)).unwrap_or_default();
                let dis = if c["disorder"].as_bool() == Some(true) { "!DISORDER" } else { "" };
                s.push_str(&format!("{}|{}{} |{},{}|{}|{}|{}/{}/{}|{:+}h/{:+}hl|{}%|{}{}{}\n",
                    id, name, cap, x, y, pop, grow, y0, y1, y2, hap, hlt, def, prod, pt, dis));
            }
            Some(s)
        }
        "units" => {
            let units = val.get("units").and_then(|v| v.as_array())?;
            let mut s = format!("Units T{} [{}] ({} total)\nid|type|xy|mov|str|hp|xp/lvl|flags\n", turn, sv, units.len());
            for u in units {
                let id = u["id"].as_i64().unwrap_or(0);
                let utype = u["type"].as_str().unwrap_or("?").trim_start_matches("UNIT_");
                let x = u["x"].as_i64().unwrap_or(0);
                let y = u["y"].as_i64().unwrap_or(0);
                let mov = u["moves"].as_f64().unwrap_or(0.0);
                let max_m = u["max_moves"].as_i64().unwrap_or(0);
                let str_v = u["str"].as_f64().unwrap_or(0.0);
                let hp = u["hp"].as_i64().unwrap_or(0);
                let xp = u["xp"].as_i64().unwrap_or(0);
                let lvl = u["lvl"].as_i64().unwrap_or(1);
                let mut flags = Vec::new();
                if u["idle"].as_bool() == Some(true) { flags.push("IDLE"); }
                if u["can_promote"].as_bool() == Some(true) { flags.push("PROMO"); }
                if u["fortified"].as_bool() == Some(true) { flags.push("FORT"); }
                if u["automated"].as_bool() == Some(true) { flags.push("AUTO"); }
                s.push_str(&format!("{}|{}|{},{}|{:.1}/{}|{:.1}|{}|{}xp/L{}|{}\n",
                    id, utype, x, y, mov, max_m, str_v, hp, xp, lvl, flags.join(",")));
            }
            Some(s)
        }
        _ => None,
    }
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
                "leaders_hint": "Call civ4_setup(action='list_options', category='leaders') for full traits/UU/UB/starting techs, or map_script='<name>' for custom map options.",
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
            "x_coords": [9, 10, 11],
            "legend": "?=fog ~=coast(salt) L=lake(fresh) g/G=grass/hill p=plains C=our_city",
            "grid": ["16: ?gL", "15: gCg", "14: ~pG"],
            "water_bodies": [
                {"kind": "coast", "lake": false, "fresh_water": false, "tiles": 1, "dir": "SW", "bbox": [9, 14, 9, 14], "touches_fog": true},
                {"kind": "lake", "lake": true, "fresh_water": true, "tiles": 1, "dir": "NE", "bbox": [11, 16, 11, 16], "coords": [[11, 16]], "touches_fog": false}
            ],
            "cover": {"for": 2, "jng": 1},
            "notables": [
                {"x": 10, "y": 15, "city": "Rome", "city_pop": 1, "city_owner": 0, "terrain": "GRASS", "res": "CORN", "river": true, "fresh_water": true, "ylds": [3,1,1]},
                {"x": 9, "y": 14, "terrain": "COAST", "water": true, "water_type": "coast", "lake": false, "fresh_water": false, "ylds": [1,0,2]},
                {"x": 11, "y": 16, "terrain": "COAST", "water": true, "water_type": "lake", "lake": true, "fresh_water": true, "ylds": [2,0,2]}
            ]
        });
        let txt = format_map_text(&val);
        assert!(txt.contains(" X: 9 0 1 (9..11)"));
        assert!(txt.contains("15: g C g"));
        assert!(txt.contains("Water: SW coast(salt) 9..9,14..14 (1t,fog); lakes(fresh): (11,16)"));
        assert!(txt.contains("Cover: forest=2 jungle=1"));
        assert!(txt.contains("CITY:Rome p1 (P0) GRASS res:CORN riv fresh 3/1/1"));
        assert!(txt.contains("(9,14) COAST(salt) 1/0/2"));
        assert!(txt.contains("(11,16) LAKE(fresh) 2/0/2"));
        // Verify compact token footprint
        assert!(txt.len() < 560);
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

    #[test]
    fn test_format_empire_summary_tsv() {
        let val = json!({
            "state_version": "t5.v2",
            "turn": 5,
            "scope": "cities",
            "cities": [
                {"id": 8192, "name": "Rome", "capital": true, "x": 12, "y": 17, "pop": 2, "grow_turns": 4, "food_diff": 3, "yields": [5, 2, 10], "happy_net": 3, "health_net": 2, "defense": 20, "production": "Worker", "prod_turns": 6, "disorder": false}
            ]
        });
        let tsv = format_empire_summary_tsv(&val).unwrap();
        assert!(tsv.contains("Rome*"));
        assert!(tsv.contains("5/2/10"));
        assert!(tsv.contains("Worker(6t)"));
        assert!(tsv.len() < 160);
    }
}
