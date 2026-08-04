use std::fs;
use std::path::Path;

use rand::Rng;

use crate::macro_vault::MacroStep;

const WEAPONS: [(&str, usize, bool, bool, bool, bool); 14] = [
    ("AK47", 0, true, true, true, true), ("LR300", 1, true, true, true, true),
    ("MP5A4", 2, true, true, true, true), ("THOMPSON", 3, true, true, true, true),
    ("Custom SMG", 4, true, true, true, true), ("HMLMG", 5, true, false, true, true),
    ("M249", 6, true, false, true, true), ("SAR", 7, true, false, true, true),
    ("M39", 8, true, false, true, true), ("P250", 9, false, false, true, false),
    ("M92", 10, false, false, true, false), ("PROTOTYPE 17", 11, false, false, false, false),
    ("PYTHON", 12, false, false, false, false), ("REVOLVER", 13, false, false, false, false),
];
const DEFAULT_RPM: [f32; 14] = [133.3, 120.0, 100.0, 113.0, 100.0, 125.0, 120.0, 174.9, 174.9, 150.0, 150.0, 600.0, 150.0, 174.9];
const DEFAULT_AT: [u64; 14] = [100, 100, 89, 100, 100, 125, 120, 75, 75, 100, 150, 175, 145, 145];
const DEFAULT_BULLETS: [usize; 14] = [30, 30, 30, 20, 24, 60, 100, 16, 20, 10, 15, 6, 6, 8];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[allow(dead_code)]
pub enum HumanizeMode { Off, Basic, Advanced }

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ModuleAvailability {
    pub sights: Vec<&'static str>,
    pub silencer: bool,
    pub muzzle_boost: bool,
}

#[derive(Clone, Debug)]
pub struct SaraOptions {
    pub slot_num: u8,
    pub sensitivity: f32,
    pub ads_sensitivity: f32,
    pub fov: f32,
    pub sight: String,
    pub silencer: bool,
    pub muzzle_boost: bool,
    pub crouch: bool,
    pub smooth_step_ms: u64,
    pub humanize: HumanizeMode,
    pub humanize_strength: f32,
}

impl Default for SaraOptions {
    fn default() -> Self { Self { slot_num: 1, sensitivity: 0.7, ads_sensitivity: 0.7, fov: 90.0, sight: "None".to_string(), silencer: false, muzzle_boost: false, crouch: true, smooth_step_ms: 5, humanize: HumanizeMode::Off, humanize_strength: 1.0 } }
}

#[derive(Clone, Debug)]
enum LuaValue { Number(f32), List(Vec<LuaValue>), Other }

pub struct SaraScriptEngine {
    raw_table: Vec<LuaValue>,
    pub script_path: Option<String>,
    pub load_error: String,
}

impl SaraScriptEngine {
    pub fn new() -> Self { Self { raw_table: Vec::new(), script_path: None, load_error: String::new() } }

    pub fn load_from_file(&mut self, path: impl AsRef<Path>) -> Result<String, String> {
        let path = path.as_ref();
        let text = fs::read_to_string(path).map_err(|err| format!("Cannot read script: {err}"))?;
        let start = text.find("qwnvnw473=").ok_or_else(|| "Table 'qwnvnw473' was not found in the script.".to_string())?;
        let table_start = text[start..].find('{').map(|offset| start + offset).ok_or_else(|| "Invalid table syntax.".to_string())?;
        let table_end = balanced_end(&text, table_start).ok_or_else(|| "Unbalanced table braces.".to_string())?;
        let mut parser = LuaParser::new(&text[table_start..=table_end]);
        let LuaValue::List(entries) = parser.parse_value()? else { return Err("The SARA table is not an array.".to_string()); };
        self.raw_table = entries;
        self.script_path = Some(path.display().to_string());
        self.load_error.clear();
        Ok(format!("Loaded {} SARA weapon tables.", self.raw_table.len()))
    }

    pub fn weapon_names() -> Vec<&'static str> { WEAPONS.iter().map(|weapon| weapon.0).collect() }

    pub fn module_availability(weapon_name: &str) -> Option<ModuleAvailability> {
        let (_, _, _, has_silencer, has_muzzle_boost, has_x16_scope) = *WEAPONS
            .iter()
            .find(|weapon| weapon.0.eq_ignore_ascii_case(weapon_name))?;
        // A profile with no optic slot must not expose a misleading `None`
        // combo in the UI.  `None` remains the persisted/default value, but
        // the list is intentionally empty so callers can hide the whole row.
        let mut sights = if weapon_name.eq_ignore_ascii_case("REVOLVER") {
            Vec::new()
        } else {
            vec!["None", "Holosight", "Handmade", "X8 Scope"]
        };
        if has_x16_scope {
            sights.push("X16 Scope");
        }
        Some(ModuleAvailability {
            sights,
            silencer: has_silencer,
            muzzle_boost: has_muzzle_boost,
        })
    }

    pub fn is_loaded(&self) -> bool { !self.raw_table.is_empty() }

    pub fn calculate_pattern(&self, weapon_name: &str, options: &SaraOptions) -> Option<Vec<MacroStep>> {
        let (name, index, has_slot2, has_silencer, has_boost, has_x16) = *WEAPONS.iter().find(|weapon| weapon.0.eq_ignore_ascii_case(weapon_name))?;
        let weapon = self.raw_table.get(index)?.as_list()?;
        let x_values = weapon.first()?.numbers()?;
        let y_values = weapon.get(1)?.numbers()?;
        let bullets = DEFAULT_BULLETS[index].min(x_values.len()).min(y_values.len());
        if bullets == 0 { return None; }
        let divisor = (-0.03 * options.sensitivity * options.ads_sensitivity * 3.6 * options.fov / 100.0).abs().max(0.01);
        let sight_multiplier = sight_multiplier(weapon, options, has_slot2, has_x16);
        let silencer_multiplier = if options.silencer && has_silencer { if index == 3 || index == 4 { 0.9 } else { 0.85 } } else { 1.0 };
        let boost_multiplier = if options.muzzle_boost && has_boost { 0.9 } else { 1.0 };
        let rpm = if options.muzzle_boost && has_boost { DEFAULT_RPM[index] * 0.9 } else { DEFAULT_RPM[index] };
        let action_ms = ((DEFAULT_AT[index] as f32) * boost_multiplier).round() as u64;
        let pause_ms = (rpm.round() as u64).saturating_sub(action_ms);
        let standing_multiplier = if options.crouch { 1.0 } else if index == 3 || index == 4 { 2.0 } else if index == 5 || index == 6 { 1.98 } else { 1.98 };
        let mut residual_x = 0.0;
        let mut residual_y = 0.0;
        let mut output = Vec::new();
        let mut rng = rand::thread_rng();
        for bullet in 0..bullets {
            let target_x = x_values[bullet] * standing_multiplier * sight_multiplier * silencer_multiplier / divisor + residual_x;
            let target_y = y_values[bullet] * standing_multiplier * sight_multiplier * silencer_multiplier / divisor + residual_y;
            let total_x = target_x.round() as i32;
            let total_y = target_y.round() as i32;
            residual_x = target_x - total_x as f32;
            residual_y = target_y - total_y as f32;
            let parts = (action_ms / options.smooth_step_ms.max(1)).max(1);
            let base_delay = action_ms / parts;
            let mut sent_x = 0;
            let mut sent_y = 0;
            for part in 1..=parts {
                let mut intended_x = ((total_x as f32) * part as f32 / parts as f32).round() as i32;
                let mut intended_y = ((total_y as f32) * part as f32 / parts as f32).round() as i32;
                if options.humanize != HumanizeMode::Off && part < parts {
                    let amplitude = if options.humanize == HumanizeMode::Basic { 0.35 } else { 0.75 } * options.humanize_strength;
                    intended_x += rng.gen_range(-amplitude..=amplitude).round() as i32;
                    intended_y += rng.gen_range(-amplitude..=amplitude).round() as i32;
                }
                let delay_ms = base_delay + if part == parts { action_ms % parts + pause_ms } else { 0 };
                output.push(MacroStep { dx: intended_x - sent_x, dy: intended_y - sent_y, delay_ms });
                sent_x = intended_x;
                sent_y = intended_y;
            }
        }
        let _ = name;
        Some(output)
    }

    pub fn summary(&self, weapon_name: &str, options: &SaraOptions) -> String {
        match self.calculate_pattern(weapon_name, options) {
            Some(steps) => format!("{weapon_name}: {} steps | dX={} | dY={}", steps.len(), steps.iter().map(|step| step.dx).sum::<i32>(), steps.iter().map(|step| step.dy).sum::<i32>()),
            None => "Failed to calculate the requested SARA profile.".to_string(),
        }
    }
}

impl LuaValue {
    fn as_list(&self) -> Option<&[LuaValue]> { if let Self::List(values) = self { Some(values) } else { None } }
    fn numbers(&self) -> Option<Vec<f32>> { self.as_list()?.iter().map(|value| match value { Self::Number(number) => Some(*number), _ => None }).collect() }
}

fn sight_multiplier(weapon: &[LuaValue], options: &SaraOptions, has_slot2: bool, has_x16: bool) -> f32 {
    let table_index = if options.slot_num == 1 || !has_slot2 { 2 } else { 3 };
    let Some(values) = weapon.get(table_index).and_then(LuaValue::numbers) else { return 1.0; };
    match options.sight.as_str() {
        "Holosight" => values.first().copied().unwrap_or(1.0),
        "X8 Scope" => values.get(1).copied().unwrap_or(1.0),
        "X16 Scope" if has_x16 => values.get(2).copied().unwrap_or(1.0),
        "Handmade" => values.last().copied().unwrap_or(0.8),
        _ => 1.0,
    }
}

fn balanced_end(text: &str, start: usize) -> Option<usize> {
    let mut depth = 0_i32;
    for (offset, char) in text[start..].char_indices() {
        match char { '{' => depth += 1, '}' => { depth -= 1; if depth == 0 { return Some(start + offset); } }, _ => {} }
    }
    None
}

struct LuaParser<'a> { source: &'a [u8], cursor: usize }
impl<'a> LuaParser<'a> {
    fn new(source: &'a str) -> Self { Self { source: source.as_bytes(), cursor: 0 } }
    fn parse_value(&mut self) -> Result<LuaValue, String> {
        self.skip_layout();
        match self.peek() {
            Some(b'{') => self.parse_list(),
            Some(b'\'' | b'"') => self.parse_string(),
            Some(b'-') | Some(b'0'..=b'9') => self.parse_number(),
            Some(_) => { self.consume_word(); Ok(LuaValue::Other) }
            None => Err("Unexpected end of SARA table.".to_string()),
        }
    }
    fn parse_list(&mut self) -> Result<LuaValue, String> {
        self.cursor += 1;
        let mut values = Vec::new();
        loop {
            self.skip_layout();
            if self.peek() == Some(b'}') { self.cursor += 1; break; }
            if self.peek() == Some(b'[') { while self.peek() != Some(b'=') && self.peek().is_some() { self.cursor += 1; } if self.peek().is_some() { self.cursor += 1; } self.skip_layout(); }
            values.push(self.parse_value()?);
            self.skip_layout();
            if self.peek() == Some(b',') || self.peek() == Some(b';') { self.cursor += 1; }
        }
        Ok(LuaValue::List(values))
    }
    fn parse_number(&mut self) -> Result<LuaValue, String> {
        let start = self.cursor;
        if self.peek() == Some(b'-') { self.cursor += 1; }
        while matches!(self.peek(), Some(b'0'..=b'9' | b'.')) { self.cursor += 1; }
        let number = std::str::from_utf8(&self.source[start..self.cursor]).ok().and_then(|value| value.parse().ok()).ok_or_else(|| "Invalid number in SARA table.".to_string())?;
        Ok(LuaValue::Number(number))
    }
    fn parse_string(&mut self) -> Result<LuaValue, String> {
        let quote = self.peek().ok_or_else(|| "Unexpected end of SARA table.".to_string())?;
        self.cursor += 1;
        let start = self.cursor;
        while self.peek().is_some_and(|byte| byte != quote) { self.cursor += 1; }
        let value = std::str::from_utf8(&self.source[start..self.cursor]).map_err(|_| "Invalid string in SARA table.".to_string())?;
        if self.peek().is_some() { self.cursor += 1; }
        Ok(value.parse::<f32>().map(LuaValue::Number).unwrap_or(LuaValue::Other))
    }
    fn skip_layout(&mut self) { while matches!(self.peek(), Some(b' ' | b'\n' | b'\r' | b'\t' | b',' | b';')) { self.cursor += 1; } }
    fn consume_word(&mut self) {
        let start = self.cursor;
        while matches!(self.peek(), Some(b'a'..=b'z' | b'A'..=b'Z' | b'0'..=b'9' | b'_' | b'.')) { self.cursor += 1; }
        if self.cursor == start && self.peek().is_some() { self.cursor += 1; }
    }
    fn peek(&self) -> Option<u8> { self.source.get(self.cursor).copied() }
}

#[cfg(test)]
mod tests {
    use super::SaraScriptEngine;

    #[test]
    fn module_availability_hides_options_missing_from_the_sara_weapon_definition() {
        let availability = SaraScriptEngine::module_availability("P250").expect("P250 must be a known SARA weapon");

        assert!(!availability.silencer);
        assert!(availability.muzzle_boost);
        assert!(!availability.sights.contains(&"X16 Scope"));
    }

    #[test]
    fn module_availability_does_not_offer_attachments_for_revolver_profiles() {
        let availability = SaraScriptEngine::module_availability("REVOLVER").expect("REVOLVER must be a known SARA weapon");

        assert!(!availability.silencer);
        assert!(!availability.muzzle_boost);
        assert!(availability.sights.is_empty());
    }

}
