/// PC Forensic Audit Module — TEST MODE ONLY
/// Scans for traces of unauthorized software without modifying anything.
/// All findings are collected and returned as a structured report.

use std::collections::{HashMap, HashSet};
use std::fs;
use std::path::{Path, PathBuf};

use rusqlite::{Connection, OpenFlags};
use winreg::enums::*;
use winreg::RegKey;

// ─── KEYWORD LISTS ───────────────────────────────────────────────────────────

/// Short / ambiguous terms — require word boundaries to avoid false positives.
/// E.g. "lua" inside "evaluates", "esp" inside "respectively", "script" inside "description".
pub static WORD_BOUNDARY_TERMS: &[&str] = &[
    "lua",     // "evaluates", "formula", "value", "plural"
    "ahk",     // Yandex tracker random params
    "esp",     // "especially", "response", "respect"
    "hack",    // standalone "hack", not "hackathon" boundary
    "hacks",
    "script",  // "description", "subscription", "manuscript"
    "scripts",
    "inject",  // bare "inject" at boundary; "injection" handled separately
    "mpgh",    // ".tmpGHEbwJ" temp folder names
    "bhop", "wpe", "ida", "cfg", "hook",
    "dma", "pico", "rp2040", "ch340", "ft232", "cp2102", "atmega", "avr", "stm32", "vjoy", "xmbc", "c2p",
];

/// Specific enough terms — matched as plain substrings anywhere.
pub static SUBSTRING_TERMS: &[&str] = &[
    "cheat", "cheating", "cheats",
    "macro", "macros",
    "autohotkey",
    "recoil", "aimbot", "aim bot", "wallhack", "wall hack",
    "triggerbot", "trigger bot", "bunny hop", "spinbot", "spin bot",
    "no recoil", "norecoil", "nospread",
    "injector", "injection", "dll inject",
    "cheat engine", "cheatengine", "x64dbg", "ollydbg",
    "bypass",
    // Hardware Cheat Boards, DMA & Emulators
    "kmbox", "kmbox b+", "kmbox net", "kmbox pro", "makercore",
    "dma card", "pcileech", "screamer dma", "captaindma", "lambdaconcept", "leechcore",
    "enigma dma", "clutchdma", "cyberdma", "starlight dma", "raptor dma", "dspair dma", "dkm dma", "ranger dma", "squirrel dma",
    "cronus zen", "cronusmax", "titan two", "titan one", "strike pack", "xim matrix", "xim apex", "xim nexus", "reasnow s1", "beloader",
    "host shield", "usb host shield", "hid spoof", "spoofed hid", "hidhide", "interception", "arduino leonardo", "atmega32u4", "esp32-s2", "esp32-s3",
    // Peripheral & Macro tools
    "bloody", "a4tech", "logitech macro", "lgs script", "ghub macro",
    "mouse mover", "rewasd", "oscar macro", "bloody7", "bloody6", "a4tech macro",
    "x-mouse button control", "xmouse", "joystick gremlin", "ds4windows", "inputmapper", "joytokey",
    // Loaders, Spooky Drivers & Reverse Engineering tools
    "kdmapper", "drvmap", "capcom.sys", "physmem", "hwid spoof", "hwid spoofer", "spoofer",
    "manual map", "manualmap", "process hacker", "processhacker", "systeminformer",
    "http debugger", "httpdebugger", "scylla", "ghidra", "wireshark",
    // Known cheat communities & Protectors
    "unknowncheats", "uc.to", "hackforums",
    "elitepvpers", "leaguecheats", "skycheats", "vmprotect", "themida",
    // Russian equivalents & Game terms
    "макрос", "макросы", "чит", "читы", "взлом",
    "инжектор", "скрипт", "скрипты", "аимбот", "валлхак", "обход",
    "приватный софт", "приват софт", "спуфер", "без отдачи", "антиотдача",
    "автострельба", "автошот", "триггербот", "радархак", "skinchanger",
    "прошивка dma", "прошивка кмбокс", "кровавая мышь",
    // Own project traces
    "sakurabot", "periph_manager", "recoil_bot", "telebot_data",
    // Hardware exploit & Market
    "hacked", "leonardo", "oplata.info", "digiseller", "plati.market", "plati.ru",
];

/// Blacklisted file extensions — strong forensic indicators of macro setups, cheat loaders, or memory dump tables.
pub static BLACKLISTED_EXTENSIONS: &[(&str, &str)] = &[
    ("amc", "A4Tech / Bloody Oscar Macro File"),
    ("brm", "Bloody / A4Tech Gun Recoil Macro"),
    ("mgh", "Logitech G-Hub Macro Script File"),
    ("ahk", "AutoHotkey Macro / Automation File"),
    ("ct",  "Cheat Engine Memory Table (.ct)"),
    ("tmem", "Cheat Engine Temporary Memory File"),
    ("vmp", "VMProtect Protected File / Project"),
    ("c2p", "Peripheral / Macro Custom Profile File"),
    ("lua", "LUA Script (Common in peripheral macro automation)"),
    ("sys", "Kernel Driver (Checked in user/temp folders as bypass driver)"),
    ("ghub", "Logitech G-HUB Macro Profile"),
    ("xmbc", "X-Mouse Button Control Profile"),
    ("kmbox", "KmBox Hardware Device Configuration File"),
];

/// Blacklisted folder names and path keywords — actively flagged by intrusive anti-cheats (EAC, BE, Vanguard).
pub static BLACKLISTED_FOLDERS: &[&str] = &[
    "bloody", "a4tech", "oscar", "bloody7", "bloody6",
    "kmbox", "cronus", "cronusmax", "xim", "dma", "pcileech", "captaindma", "screamer",
    "logitech gaming software", "ghub macro", "razer synapse",
    "interception", "hid-hide", "hidhide", "vjoy", "key-mapper", "rewasd",
    "titan two", "usb host shield",
    "unknowncheats", "cheat engine", "cheatengine", "kdmapper", "drvmap",
    "aimbot", "wallhack", "x64dbg", "ollydbg", "process hacker", "systeminformer",
    "cheat", "cheating", "hacks", "macro", "macros", "norecoil", "no-recoil", "no recoil",
    "spoofer", "hwid spoof", "hwid-spoofer", "hwid spoofer", "vmprotect", "themida",
    "питы", "читы", "макросы", "взломы", "приватный софт", "приват софт",
    "рекойл", "аимбот", "валлхак", "инжектор", "спуфер", "обход",
    "sakurabot", "periph_manager", "recoil_bot", "telebot_data",
];

// ─── WHITELISTS ───────────────────────────────────────────────────────────────

/// URL patterns that are known safe — OAuth and authentication endpoints.
/// Matches in general logs are skipped (NEVER applied to browser history/cache).
pub static DOMAIN_WHITELIST: &[&str] = &[
    "accounts.google.com",
    "accounts.google.ru",
    "auth.openai.com",
    "adobeid-na1.services.adobe.com",
    "localhost:",
    "127.0.0.1:",
    "oauth2/auth",
    "oauth/consent",
    "signin/oauth",
    "code_challenge=",
    "/auth/callback?",
    "i-trailer.ru",       // Ad network banner domain containing "avr.i-trailer.ru"
    "avr.i-trailer.ru",
];

/// Source file or path fragments — known false-positive producers.
pub static SOURCE_WHITELIST: &[&str] = &[
    "dd_vcredist",      // VC++ redist installer logs — "lua" in "evaluates"
    "vcredist",
    "dd_ndp",           // .NET framework logs
    "dotnetfx",
    "capturecor",       // NVIDIA CaptureCore.log — "lua" in "evaluates to true"
    "dd_setup",
    ".tmpgh",           // Random temp folder names matching "mpgh"
    "dependencyinjection", // .NET C# DependencyInjection framework
    "dependency_injection",
    "arduino15\\packages\\arduino\\hardware\\avr", // Standard Arduino IDE official AVR core package
    "site-packages\\pico",                         // Standard Python Pico framework
    "pico-sdk",                                    // Official Raspberry Pi Pico C SDK
];

// ─── FINDING STRUCTURE ───────────────────────────────────────────────────────

#[derive(Debug, Clone)]
pub struct AuditFinding {
    pub category: String,
    pub source: String,
    pub detail: String,
    pub matched_term: String,
    pub severity: FindingSeverity,
    pub suppressed: bool,      // true = whitelisted or low confidence score
    pub suppress_reason: String,
    pub score: u32,            // 0..100 confidence score (A+C scoring system)
    pub score_reason: String,  // Explanation of score factors
}

#[derive(Debug, Clone, PartialEq)]
pub enum FindingSeverity {
    Critical,
    Moderate,
    Info,
}

impl FindingSeverity {
    #[allow(dead_code)]
    pub fn label(&self) -> &'static str {
        match self {
            FindingSeverity::Critical => "CRITICAL",
            FindingSeverity::Moderate => "MODERATE",
            FindingSeverity::Info     => "INFO",
        }
    }
}

pub struct AuditReport {
    pub findings: Vec<AuditFinding>,
    #[allow(dead_code)]
    pub errors: Vec<String>,
}

#[allow(dead_code)]
impl AuditReport {
    pub fn new() -> Self {
        Self { findings: Vec::new(), errors: Vec::new() }
    }

    pub fn add_finding(&mut self, category: &str, source: &str, detail: &str, matched_term: &str) {
        let severity = classify_severity(matched_term);
        let (mut suppressed, mut suppress_reason) = check_whitelist(category, source, detail, matched_term);
        
        let (score, score_reason) = calculate_score(category, source, detail, matched_term, &severity, suppressed);
        
        if !suppressed && score < 50 {
            suppressed = true;
            suppress_reason = format!("Low confidence score ({} < 50) — likely false positive", score);
        }

        self.findings.push(AuditFinding {
            category: category.to_string(),
            source: source.to_string(),
            detail: detail.to_string(),
            matched_term: matched_term.to_string(),
            severity,
            suppressed,
            suppress_reason,
            score,
            score_reason,
        });
    }

    pub fn real_findings(&self) -> Vec<&AuditFinding> {
        self.findings.iter().filter(|f| !f.suppressed).collect()
    }

    pub fn suppressed_findings(&self) -> Vec<&AuditFinding> {
        self.findings.iter().filter(|f| f.suppressed).collect()
    }

    pub fn total(&self) -> usize {
        self.real_findings().len()
    }

    pub fn total_suppressed(&self) -> usize {
        self.suppressed_findings().len()
    }

    pub fn critical_count(&self) -> usize {
        self.real_findings().iter().filter(|f| f.severity == FindingSeverity::Critical).count()
    }

    pub fn summary_by_category(&self) -> HashMap<String, usize> {
        let mut map: HashMap<String, usize> = HashMap::new();
        for f in self.real_findings() {
            *map.entry(f.category.clone()).or_insert(0) += 1;
        }
        map
    }
}

fn calculate_score(
    category: &str,
    source: &str,
    detail: &str,
    term: &str,
    _severity: &FindingSeverity,
    is_whitelisted: bool,
) -> (u32, String) {
    if is_whitelisted {
        return (0, "0 (Whitelisted domain or source)".to_string());
    }

    let mut score: i32;
    let mut reasons = Vec::new();

    let s_lc = source.to_lowercase();
    let d_lc = detail.to_lowercase();
    let t_lc = term.to_lowercase();

    // 1. Category base score (C-factor)
    let auto_clean_cats = [
        "Browser History", "Browser Autofill", "Browser Downloads", "Prefetch",
        "Registry — UserAssist", "Registry — MUICache", "Registry — AppCompatFlags", "Registry — Startup",
        "Recent Files (LNK)", "Jump Lists", "Windows Timeline",
        "DNS Cache", "Recycle Bin forensics", "USB device history",
        "Installed programs", "Game Files", "Video Recordings", "System Tray Icons", "Social apps"
    ];
    let is_safe_cat = auto_clean_cats.iter().any(|&c| category.contains(c));
    let is_process_cat = category.contains("Running processes") || category.contains("Scheduled Tasks");

    let is_desktop_dl = s_lc.contains("desktop") || s_lc.contains("downloads");
    let is_temp_appdata = s_lc.contains("appdata") || s_lc.contains("temp");

    if is_safe_cat || is_process_cat {
        score = 85;
        reasons.push("Base 85 (High confidence category: cache/history/process/registry)");
    } else if is_desktop_dl && !is_temp_appdata {
        score = 85;
        reasons.push("Base 85 (Explicit file on Desktop or Downloads)");
    } else {
        score = 45;
        reasons.push("Base 45 (General logs/temp/filesystem noise)");
    }

    if t_lc.starts_with('.') || d_lc.contains("blacklisted extension") || d_lc.contains("blacklisted folder") {
        score = score.max(85);
        reasons.push("Base 85+ (Blacklisted macro/cheat extension or folder name)");
    }

    // 2. Term specificity weights (A-factor)
    let high_spec = [
        "unknowncheats", "uc.to", "hackforums", "elitepvpers", "cheat engine", "cheatengine", 
        "x64dbg", "ollydbg", "aimbot", "wallhack", "spinbot", "norecoil", "no recoil", "triggerbot", 
        "bloody", "a4tech", "xim apex", "interception", "hid spoof", "sakurabot", "periph_manager", 
        "recoil_bot", "макрос", "макросы", "чит", "читы", "взлом", "инжектор", "аимбот", "валлхак",
        "kdmapper", "drvmap", "hwid", "spoofer", "amc", "brm", "ct file", "oscar", "rewasd", "hidhide",
        "process hacker", "systeminformer", "спуфер", "антиотдача", "автошот", "cheat", "cheats", "macro", "macros", "loader"
    ];
    let ambiguous = ["script", "scripts", "inject", "bypass", "hack", "hacks", "lua", "esp", "bhop", "wpe", "cfg", "hook"];

    if high_spec.iter().any(|&k| t_lc.contains(k)) {
        score += 30;
        reasons.push("+30 (unambiguous target keyword)");
    } else if ambiguous.contains(&t_lc.as_str()) {
        if score == 45 {
            score -= 20;
            reasons.push("-20 (ambiguous term in general log/temp)");
        } else {
            score -= 10;
            reasons.push("-10 (ambiguous term in history/cache/desktop)");
        }
    } else {
        score += 15;
        reasons.push("+15 (standard target term)");
    }

    // 3. Context noise reducers & false positive detection (never applied to browser history / safe cache)
    let js_artifacts = [".tmp.js", ".mjs", "object.create", "object.defineproperty", "prototype.hasown", "var e="];
    if score < 85 && js_artifacts.iter().any(|&p| s_lc.contains(p) || d_lc.contains(p)) {
        score -= 60;
        reasons.push("-60 (JavaScript/Electron bundle noise)");
    }

    let benign_logs = [
        "nglclient", "forcesubmitbypass", "applocker", 
        "microsoft-windows-applocker", "codeium", "unleash"
    ];
    if score < 85 && benign_logs.iter().any(|&p| s_lc.contains(p) || d_lc.contains(p)) {
        score -= 60;
        reasons.push("-60 (known vendor/system benign log)");
    }

    // 4. Context enhancers (true positive signals)
    if s_lc.ends_with(".exe") || s_lc.ends_with(".dll") || s_lc.ends_with(".sys") || d_lc.contains(".dmp") {
        if t_lc.contains("periph_manager") || t_lc.contains("sakura") {
            score += 40;
            reasons.push("+40 (own project execution/crash trace)");
        } else if !is_safe_cat {
            score += 20;
            reasons.push("+20 (binary executable file)");
        }
    }

    // 5. Game Context Enhancer (Attention Focus)
    let weapons = [
        // Rust
        "ak47", "ak-47", "m249", "mp5", "tommy", "thompson", "lr300", "lr-300", "beryl", "custom smg", "python", "semi auto", "sar", "m39", "hmlg",
        // Apex Legends
        "r301", "r-301", "flatline", "r99", "r-99", "spitfire", "volt", "car smg", "nemesis", "havoc", "devotion", "hemlok",
        // CS:GO / CS2 & Valorant
        "m4a1", "m4a4", "vandal", "phantom", "spectre", "odin", "ares", "stinger",
        // PUBG & Tarkov & R6S
        "m416", "brena", "vector", "val", "vss", "ash", "jager", "smg-11", "recoil", "spray", "pattern", "holo", "8x", "4x", "16x"
    ];
    let games = [
        "rust", "apex", "csgo", "cs2", "counterstrike", "valorant", "pubg", "tarkov", "escapefromtarkov",
        "r6s", "rainbowsix", "siege", "fortnite", "cod", "warzone", "modernwarfare", "overwatch", "paladins"
    ];

    let check_loose = |text: &str, term: &str| -> bool {
        let mut start = 0;
        while let Some(rel) = text[start..].find(term) {
            let abs = start + rel;
            let before = if abs == 0 { ' ' } else { text[..abs].chars().next_back().unwrap_or(' ') };
            let after = text[abs + term.len()..].chars().next().unwrap_or(' ');
            // We allow underscores and numbers to be part of the boundary, so we check if it's alphabetic.
            if !before.is_alphabetic() && !after.is_alphabetic() {
                return true;
            }
            start = abs + term.len();
        }
        false
    };

    let has_weapon = weapons.iter().any(|&w| s_lc.contains(w) || d_lc.contains(w));
    let has_game = games.iter().any(|&g| check_loose(&s_lc, g) || check_loose(&d_lc, g));

    let macro_exts = [".lua", ".ahk", ".amc", ".brm", ".mac"];
    let has_macro_ext = macro_exts.iter().any(|&ext| s_lc.contains(ext) || d_lc.contains(ext));

    if has_game || has_weapon {
        if has_macro_ext {
            score = score.max(100);
            reasons.push("Max 100 (Attention Focus: Macro extension paired with game/weapon)");
        } else if ambiguous.contains(&t_lc.as_str()) || t_lc.contains("macro") || t_lc.contains("script") {
            score += 45;
            reasons.push("+45 (Attention Focus: Cheat/Script term paired with game/weapon)");
        } else {
            score += 25;
            reasons.push("+25 (Attention Focus: General match in game context)");
        }
    }

    let final_score = score.clamp(0, 100) as u32;
    (final_score, format!("Score {}: {}", final_score, reasons.join(", ")))
}

fn classify_severity(term: &str) -> FindingSeverity {
    let own_terms = ["sakurabot", "periph_manager", "recoil_bot"];
    let indirect = [
        "ahk", "autohotkey", "lua", "cheat engine", "x64dbg", "ollydbg",
        "unknowncheats", "mpgh", "hackforums", "elitepvpers",
        "xim apex", "interception", "logitech macro", "lgs script", "ghub macro",
        "cheatengine", "bypass", "inject", "injector", "injection", "dll inject",
        "script", "scripts",
    ];
    let t = term.to_lowercase();
    if own_terms.iter().any(|&s| t.contains(s)) {
        FindingSeverity::Info
    } else if indirect.iter().any(|&s| t.contains(s)) {
        FindingSeverity::Moderate
    } else {
        FindingSeverity::Critical
    }
}

fn check_whitelist(category: &str, source: &str, detail: &str, term: &str) -> (bool, String) {
    let s_lc = source.to_lowercase();
    let d_lc = detail.to_lowercase();
    let t_lc = term.to_lowercase();

    for &pat in DOMAIN_WHITELIST {
        if d_lc.contains(pat) || s_lc.contains(pat) { return (true, format!("domain whitelist: {}", pat)); }
    }

    let auto_clean_cats = [
        "Browser History", "Browser Autofill", "Browser Downloads", "Prefetch",
        "Recent Files (LNK)", "Jump Lists", "Windows Timeline",
        "DNS Cache", "Event Log Clearing", "Recycle Bin",
    ];
    if auto_clean_cats.iter().any(|&c| category.contains(c)) {
        return (false, String::new());
    }

    for &pat in SOURCE_WHITELIST {
        if s_lc.contains(pat) { return (true, format!("source whitelist: {}", pat)); }
    }
    if d_lc.contains("periph_manager") || s_lc.contains("periph_manager") {
        return (true, "source whitelist: periph_manager".to_string());
    }
    if d_lc.contains("easyanticheat") || s_lc.contains("easyanticheat")
        || d_lc.contains("battleye") || s_lc.contains("battleye")
        || d_lc.contains("punkbuster") || s_lc.contains("punkbuster")
    {
        return (true, "Anti-Cheat components are safe".to_string());
    }
    if t_lc == "script" || t_lc == "scripts" || t_lc == "lua" {
        return (true, "Very common term in safe categories (script/lua)".to_string());
    }
    (false, String::new())
}

fn is_word_char(c: char) -> bool {
    c.is_alphanumeric() || c == '_'
}

fn matches_word_boundary(text: &str, term: &str) -> bool {
    let tlen = term.len();
    if tlen == 0 { return false; }
    let mut start = 0;
    while start + tlen <= text.len() {
        match text.get(start..).and_then(|s| s.find(term)) {
            None => break,
            Some(rel) => {
                let abs = start + rel;
                let before_ok = abs == 0 || !is_word_char(text[..abs].chars().next_back().unwrap_or(' '));
                let after_ok  = abs + tlen >= text.len() || !is_word_char(text[abs + tlen..].chars().next().unwrap_or(' '));
                if before_ok && after_ok {
                    return true;
                }
                start = abs + tlen;
            }
        }
    }
    false
}

/// Returns the first matching trigger term, or None.
pub fn contains_trigger(text: &str) -> Option<String> {
    let lc = text.to_lowercase();

    for &term in WORD_BOUNDARY_TERMS {
        if matches_word_boundary(&lc, term) {
            return Some(term.to_string());
        }
    }
    for &term in SUBSTRING_TERMS {
        if lc.contains(term) {
            return Some(term.to_string());
        }
    }
    None
}

/// Decodes Windows UserAssist ROT13 encoding
fn decode_rot13(input: &str) -> String {
    input.chars().map(|c| match c {
        'a'..='m' | 'A'..='M' => (c as u8 + 13) as char,
        'n'..='z' | 'N'..='Z' => (c as u8 - 13) as char,
        _ => c,
    }).collect()
}

// ─── MAIN AUDIT ENTRY POINT ──────────────────────────────────────────────────

pub fn run_full_audit(progress: &mut dyn FnMut(&str)) -> AuditReport {
    let mut report = AuditReport::new();

    progress("[ 1/23 ] Scanning Windows Registry (UserAssist, MUICache, AppCompat, Run keys)...");
    audit_registry(&mut report);

    progress("[ 2/23 ] Scanning browser history databases (Chrome, Edge, Firefox, Opera, Brave, Yandex)...");
    audit_browser_history(&mut report);

    progress("[ 3/23 ] Scanning browser autofill / keyword search data...");
    audit_browser_keywords(&mut report);

    progress("[ 4/23 ] Scanning browser download history...");
    audit_browser_downloads(&mut report);

    progress("[ 5/23 ] Scanning Windows Recent files & LNK shortcuts...");
    audit_recent_files(&mut report);

    progress("[ 6/23 ] Scanning Windows Jump Lists (AutomaticDestinations / CustomDestinations)...");
    audit_jump_lists(&mut report);

    progress("[ 7/23 ] Scanning Windows Timeline (ActivitiesCache.db)...");
    audit_windows_timeline(&mut report);

    progress("[ 8/23 ] Scanning Windows Prefetch files (C:\\Windows\\Prefetch)...");
    audit_prefetch(&mut report);

    progress("[ 9/23 ] Scanning NVIDIA GeForce Experience & ShadowPlay logs...");
    audit_nvidia(&mut report);

    progress("[ 10/23 ] Scanning filesystem (Desktop, Downloads, Documents, AppData)...");
    audit_filesystem(&mut report);

    progress("[ 11/23 ] Scanning Temp directories & application logs...");
    audit_temp_and_logs(&mut report);

    progress("[ 12/23 ] DNS cache (ipconfig /displaydns)...");
    audit_dns_cache(&mut report);

    progress("[ 13/23 ] Running processes & scheduled tasks...");
    audit_processes_and_startup(&mut report);

    progress("[ 14/23 ] Windows Event Log clearing (Event IDs 104, 1102)...");
    audit_event_log_clearing(&mut report);

    progress("[ 15/23 ] Recycle Bin forensics...");
    audit_recycle_bin(&mut report);

    progress("[ 16/23 ] USB device history...");
    audit_usb_history(&mut report);

    progress("[ 17/23 ] Installed programs (Add/Remove)...");
    audit_installed_programs(&mut report);

    progress("[ 18/23 ] Game files & media recordings...");
    audit_game_files(&mut report);
    audit_media_recordings(&mut report);

    progress("[ 19/23 ] System Tray Icons history...");
    audit_tray_icons(&mut report);

    progress("[ 20/23 ] Social apps (Discord LevelDB, Telegram Downloads)...");
    audit_social_apps(&mut report);

    progress("[ 21/23 ] NTFS USN Journal ($UsnJrnl) deleted file forensics...");
    audit_usn_journal(&mut report);

    progress("[ 22/23 ] Deep Windows Artifacts (ShimCache, Driver History, Service Keys)...");
    audit_deep_artifacts(&mut report);

    progress("[ 23/23 ] Timeline Evidence Fusion & Multi-Vector Correlation...");
    correlate_timeline_evidence(&mut report);

    report
}

// ─── 1. WINDOWS REGISTRY ─────────────────────────────────────────────────────

fn audit_registry(report: &mut AuditReport) {
    let hkcu = RegKey::predef(HKEY_CURRENT_USER);

    // UserAssist — recently launched .exe paths (ROT13 encoded)
    let ua_path = r"Software\Microsoft\Windows\CurrentVersion\Explorer\UserAssist";
    if let Ok(ua_root) = hkcu.open_subkey(ua_path) {
        for guid_res in ua_root.enum_keys().flatten() {
            let count_path = format!(r"{}\{}\Count", ua_path, guid_res);
            if let Ok(count_key) = hkcu.open_subkey(&count_path) {
                for val_res in count_key.enum_values().flatten() {
                    let decoded = decode_rot13(&val_res.0);
                    if let Some(term) = contains_trigger(&decoded) {
                        report.add_finding(
                            "Registry — UserAssist",
                            &format!("HKCU\\{}\\{}\\Count", ua_path, guid_res),
                            &format!("Decoded path: {}", decoded),
                            &term,
                        );
                    }
                }
            }
        }
    }

    // MUICache — display names of launched executables
    let mui_path = r"Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\MuiCache";
    if let Ok(mui_key) = hkcu.open_subkey(mui_path) {
        for val_res in mui_key.enum_values().flatten() {
            let name_trigger = contains_trigger(&val_res.0);
            let data_trigger = {
                let s: String = mui_key.get_value(&val_res.0).unwrap_or_default();
                contains_trigger(&s)
            };
            if let Some(term) = name_trigger.or(data_trigger) {
                report.add_finding(
                    "Registry — MUICache",
                    &format!("HKCU\\{}", mui_path),
                    &format!("Key: {}", val_res.0),
                    &term,
                );
            }
        }
    }

    // AppCompatFlags
    let compat_paths = [
        r"Software\Microsoft\Windows NT\CurrentVersion\AppCompatFlags\CompatibilityAssistant\Store",
        r"Software\Microsoft\Windows NT\CurrentVersion\AppCompatFlags\Layers",
    ];
    for compat_path in &compat_paths {
        if let Ok(compat_key) = hkcu.open_subkey(compat_path) {
            for val_res in compat_key.enum_values().flatten() {
                if let Some(term) = contains_trigger(&val_res.0) {
                    report.add_finding(
                        "Registry — AppCompatFlags",
                        &format!("HKCU\\{}", compat_path),
                        &format!("Entry: {}", val_res.0),
                        &term,
                    );
                }
            }
        }
    }

    // Run / RunOnce HKCU + HKLM
    let run_paths_hkcu = [
        r"Software\Microsoft\Windows\CurrentVersion\Run",
        r"Software\Microsoft\Windows\CurrentVersion\RunOnce",
    ];
    for run_path in &run_paths_hkcu {
        if let Ok(run_key) = hkcu.open_subkey(run_path) {
            for val_res in run_key.enum_values().flatten() {
                let val_str: String = run_key.get_value(&val_res.0).unwrap_or_default();
                if let Some(term) = contains_trigger(&val_res.0).or_else(|| contains_trigger(&val_str)) {
                    report.add_finding(
                        "Registry — Startup (Run)",
                        &format!("HKCU\\{}", run_path),
                        &format!("{} = {}", val_res.0, val_str),
                        &term,
                    );
                }
            }
        }
    }

    let hklm = RegKey::predef(HKEY_LOCAL_MACHINE);
    let run_paths_hklm = [
        r"SOFTWARE\Microsoft\Windows\CurrentVersion\Run",
        r"SOFTWARE\Microsoft\Windows\CurrentVersion\RunOnce",
    ];
    for run_path in &run_paths_hklm {
        if let Ok(run_key) = hklm.open_subkey(run_path) {
            for val_res in run_key.enum_values().flatten() {
                let val_str: String = run_key.get_value(&val_res.0).unwrap_or_default();
                if let Some(term) = contains_trigger(&val_res.0).or_else(|| contains_trigger(&val_str)) {
                    report.add_finding(
                        "Registry — Startup HKLM (Run)",
                        &format!("HKLM\\{}", run_path),
                        &format!("{} = {}", val_res.0, val_str),
                        &term,
                    );
                }
            }
        }
    }

    // RecentDocs MRU
    let mru_paths = [
        r"Software\Microsoft\Windows\CurrentVersion\Explorer\RecentDocs",
        r"Software\Microsoft\Windows\CurrentVersion\Explorer\ComDlg32\OpenSavePidlMRU",
        r"Software\Microsoft\Windows\CurrentVersion\Explorer\ComDlg32\LastVisitedPidlMRU",
    ];
    for mru_path in &mru_paths {
        if let Ok(mru_key) = hkcu.open_subkey(mru_path) {
            for val_res in mru_key.enum_values().flatten() {
                if let Some(term) = contains_trigger(&val_res.0) {
                    report.add_finding(
                        "Registry — RecentDocs MRU",
                        &format!("HKCU\\{}", mru_path),
                        &format!("Subkey: {}", val_res.0),
                        &term,
                    );
                }
            }
        }
    }

    // TypedPaths — paths typed into Explorer address bar
    let typed_path = r"Software\Microsoft\Windows\CurrentVersion\Explorer\TypedPaths";
    if let Ok(typed_key) = hkcu.open_subkey(typed_path) {
        for val_res in typed_key.enum_values().flatten() {
            let val_str: String = typed_key.get_value(&val_res.0).unwrap_or_default();
            if let Some(term) = contains_trigger(&val_str) {
                report.add_finding(
                    "Registry — Explorer TypedPaths",
                    &format!("HKCU\\{}", typed_path),
                    &format!("{} = {}", val_res.0, val_str),
                    &term,
                );
            }
        }
    }
}

// ─── 2. UNIVERSAL BROWSER SCANNER (HISTORY & AUTOFILL) ──────────────────────

/// Universally discovers all Chromium and Gecko (Firefox/Tor/LibreWolf) based browser databases across Windows.
/// Dynamically enumerates ALL user profile directories (Default, Profile 1..50, Guest, Personal, Firefox hashes).
fn find_browser_databases(target_filename: &str) -> Vec<(String, String)> {
    let local = std::env::var("LOCALAPPDATA").unwrap_or_default();
    let roaming = std::env::var("APPDATA").unwrap_or_default();
    let profile = std::env::var("USERPROFILE").unwrap_or_default();

    let mut results = Vec::new();

    // Comprehensive registry of vendor root directories for modern PC browsers
    let browser_roots: &[(&str, String)] = &[
        // Chromium family
        ("Google Chrome",         format!(r"{}\Google\Chrome\User Data", local)),
        ("Google Chrome Beta",    format!(r"{}\Google\Chrome Beta\User Data", local)),
        ("Google Chrome Canary",  format!(r"{}\Google\Chrome Canary\User Data", local)),
        ("Microsoft Edge",        format!(r"{}\Microsoft\Edge\User Data", local)),
        ("Microsoft Edge Beta",   format!(r"{}\Microsoft\Edge Beta\User Data", local)),
        ("Microsoft Edge Dev",    format!(r"{}\Microsoft\Edge Dev\User Data", local)),
        ("Brave Browser",         format!(r"{}\BraveSoftware\Brave-Browser\User Data", local)),
        ("Yandex Browser",        format!(r"{}\Yandex\YandexBrowser\User Data", local)),
        ("Vivaldi Browser",       format!(r"{}\Vivaldi\User Data", local)),
        ("Thorium Browser",       format!(r"{}\Thorium\User Data", local)),
        ("Cent Browser",          format!(r"{}\CentBrowser\User Data", local)),
        ("Supermium",             format!(r"{}\Supermium\User Data", local)),
        ("Arc Browser",           format!(r"{}\Arc\User Data", local)),
        ("Sidekick",              format!(r"{}\Sidekick\User Data", local)),
        ("Avast Secure Browser",  format!(r"{}\Avast Software\Browser\User Data", local)),
        ("AVG Secure Browser",    format!(r"{}\AVG\Browser\User Data", local)),
        ("CCleaner Browser",      format!(r"{}\CCleaner\CCleaner Browser\User Data", local)),
        ("Comodo Dragon",         format!(r"{}\Comodo\Dragon\User Data", local)),
        ("360 Chrome",            format!(r"{}\360Chrome\Chrome\User Data", local)),
        ("Chromium",              format!(r"{}\Chromium\User Data", local)),
        ("Opera Stable",          format!(r"{}\Opera Software\Opera Stable", roaming)),
        ("Opera GX",              format!(r"{}\Opera Software\Opera GX Stable", roaming)),
        ("Opera Crypto",          format!(r"{}\Opera Software\Opera Crypto Stable", roaming)),
        ("Opera Neon",            format!(r"{}\Opera Software\Opera Neon\User Data", local)),
        // Gecko / Firefox family
        ("Mozilla Firefox",       format!(r"{}\Mozilla\Firefox\Profiles", roaming)),
        ("LibreWolf (Roaming)",   format!(r"{}\LibreWolf\Profiles", roaming)),
        ("LibreWolf (Local)",     format!(r"{}\librewolf\Profiles", local)),
        ("Waterfox",              format!(r"{}\Waterfox\Profiles", roaming)),
        ("Pale Moon",             format!(r"{}\Moonchild Productions\Pale Moon\Profiles", roaming)),
        ("Comodo IceDragon",      format!(r"{}\Comodo\IceDragon\Profiles", roaming)),
        ("Tor Browser (Desktop)", format!(r"{}\Desktop\Tor Browser\Browser\TorBrowser\Data\Browser", profile)),
        ("Tor Browser (Downloads)", format!(r"{}\Downloads\Tor Browser\Browser\TorBrowser\Data\Browser", profile)),
    ];

    for (browser_name, root_path) in browser_roots {
        let base_dir = Path::new(root_path);
        if !base_dir.exists() { continue; }

        // 1. Check direct root (e.g. older Opera Stable versions put History in the root directory)
        let root_db = base_dir.join(target_filename);
        if root_db.exists() {
            results.push((format!("{} (Root)", browser_name), root_db.to_string_lossy().to_string()));
        }

        // 2. Iterate subdirectories (Profile 1..50, Default, Guest, Firefox profile hashes, etc.)
        if let Ok(entries) = fs::read_dir(base_dir) {
            for entry in entries.flatten() {
                let sub_path = entry.path();
                if sub_path.is_dir() {
                    let db_path = sub_path.join(target_filename);
                    if db_path.exists() {
                        let prof_name = entry.file_name().to_string_lossy().to_string();
                        results.push((format!("{} [{}]", browser_name, prof_name), db_path.to_string_lossy().to_string()));
                    }
                    // Depth 2 check (for nested Gecko or custom portable browser profiles)
                    if let Ok(sub_entries) = fs::read_dir(&sub_path) {
                        for sub_entry in sub_entries.flatten() {
                            if sub_entry.path().is_dir() {
                                let db_deep = sub_entry.path().join(target_filename);
                                if db_deep.exists() {
                                    let deep_name = sub_entry.file_name().to_string_lossy().to_string();
                                    results.push((format!("{} [{}]", browser_name, deep_name), db_deep.to_string_lossy().to_string()));
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    results
}

fn audit_browser_history(report: &mut AuditReport) {
    // Collect both Chromium ("History") and Gecko ("places.sqlite") history databases
    let mut db_list = find_browser_databases("History");
    db_list.extend(find_browser_databases("places.sqlite"));

    for (profile_label, db_path) in db_list {
        let temp = format!("{}.hist_tmp", &db_path);
        if fs::copy(&db_path, &temp).is_err() { continue; }

        if let Ok(conn) = Connection::open_with_flags(&temp, OpenFlags::SQLITE_OPEN_READ_ONLY) {
            // Check Chromium history table ('urls') and Gecko history table ('moz_places')
            for q in &[
                "SELECT url, title FROM urls LIMIT 100000",
                "SELECT url, title FROM moz_places LIMIT 100000",
            ] {
                if let Ok(mut stmt) = conn.prepare(q) {
                    let _ = stmt.query_map([], |row| {
                        let url: String = row.get(0).unwrap_or_default();
                        let title: String = row.get(1).unwrap_or_default();
                        Ok((url, title))
                    }).map(|rows| {
                        for (url, title) in rows.flatten() {
                            let combined = format!("{} {}", url, title);
                            if let Some(term) = contains_trigger(&combined) {
                                report.add_finding(
                                    "Browser History",
                                    &format!("{} — History DB", profile_label),
                                    &format!("URL: {} | Title: {}", url, title),
                                    &term,
                                );
                            }
                        }
                    });
                }
            }
        }
        let _ = fs::remove_file(&temp);
    }
}

// ─── 3. BROWSER AUTOFILL / KEYWORD DATA ──────────────────────────────────────

fn audit_browser_keywords(report: &mut AuditReport) {
    // Collect both Chromium ("Web Data") and Gecko ("formhistory.sqlite") autofill/keyword databases
    let mut db_list = find_browser_databases("Web Data");
    db_list.extend(find_browser_databases("formhistory.sqlite"));

    for (profile_label, db_path) in db_list {
        let temp = format!("{}.autofill_tmp", &db_path);
        if fs::copy(&db_path, &temp).is_err() { continue; }

        if let Ok(conn) = Connection::open_with_flags(&temp, OpenFlags::SQLITE_OPEN_READ_ONLY) {
            // 1. Check Chromium Web Data tables
            for table in &["autofill", "autofill_profile_names", "keywords"] {
                let q = if *table == "keywords" {
                    format!("SELECT short_name, keyword FROM {} LIMIT 10000", table)
                } else {
                    format!("SELECT name, value FROM {} LIMIT 10000", table)
                };
                if let Ok(mut stmt) = conn.prepare(&q) {
                    let _ = stmt.query_map([], |row| {
                        let col1: String = row.get(0).unwrap_or_default();
                        let col2: String = row.get(1).unwrap_or_default();
                        Ok((col1, col2))
                    }).map(|rows| {
                        for (col1, col2) in rows.flatten() {
                            let combined = format!("{} {}", col1, col2);
                            if let Some(term) = contains_trigger(&combined) {
                                report.add_finding(
                                    "Browser Autofill",
                                    &format!("{} — Web Data ({})", profile_label, table),
                                    &format!("Entry: {} = {}", col1, col2),
                                    &term,
                                );
                            }
                        }
                    });
                }
            }

            // 2. Check Firefox / Gecko formhistory.sqlite
            if let Ok(mut stmt) = conn.prepare("SELECT fieldname, value FROM moz_formhistory LIMIT 20000") {
                let _ = stmt.query_map([], |row| {
                    let fname: String = row.get(0).unwrap_or_default();
                    let fval: String = row.get(1).unwrap_or_default();
                    Ok((fname, fval))
                }).map(|rows| {
                    for (fname, fval) in rows.flatten() {
                        let combined = format!("{} {}", fname, fval);
                        if let Some(term) = contains_trigger(&combined) {
                            report.add_finding(
                                "Browser Autofill",
                                &format!("{} — Form History", profile_label),
                                &format!("Field: {} = {}", fname, fval),
                                &term,
                            );
                        }
                    }
                });
            }
        }
        let _ = fs::remove_file(&temp);
    }
}

// ─── 4. RECENT FILES (LNK) ───────────────────────────────────────────────────

fn audit_recent_files(report: &mut AuditReport) {
    let appdata = std::env::var("APPDATA").unwrap_or_default();
    let recent_dir = format!(r"{}\Microsoft\Windows\Recent", appdata);
    if let Ok(entries) = fs::read_dir(&recent_dir) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            if let Some(term) = contains_trigger(&name) {
                report.add_finding("Recent Files (LNK)", &recent_dir, &format!("Shortcut: {}", name), &term);
            }
        }
    }
}

// ─── 5. JUMP LISTS ───────────────────────────────────────────────────────────

fn audit_jump_lists(report: &mut AuditReport) {
    let appdata = std::env::var("APPDATA").unwrap_or_default();
    let dirs = [
        format!(r"{}\Microsoft\Windows\Recent\AutomaticDestinations", appdata),
        format!(r"{}\Microsoft\Windows\Recent\CustomDestinations", appdata),
    ];
    for dir in &dirs {
        if let Ok(entries) = fs::read_dir(dir) {
            for entry in entries.flatten() {
                let path = entry.path();
                if let Ok(bytes) = fs::read(&path) {
                    // Extract printable ASCII runs (≥4 chars) from binary jump list
                    let mut runs: Vec<String> = Vec::new();
                    let mut current = String::new();
                    for &b in &bytes {
                        if b >= 0x20 && b < 0x7F {
                            current.push(b as char);
                        } else {
                            if current.len() >= 4 {
                                runs.push(current.clone());
                            }
                            current.clear();
                        }
                    }
                    let readable = runs.join(" ");
                    if let Some(term) = contains_trigger(&readable) {
                        report.add_finding(
                            "Jump Lists",
                            dir,
                            &format!("File: {}", path.file_name().unwrap_or_default().to_string_lossy()),
                            &term,
                        );
                    }
                }
            }
        }
    }
}

// ─── 6. WINDOWS TIMELINE ─────────────────────────────────────────────────────

fn audit_windows_timeline(report: &mut AuditReport) {
    let local = std::env::var("LOCALAPPDATA").unwrap_or_default();
    let cdp_root = format!(r"{}\ConnectedDevicesPlatform", local);

    let mut db_paths: Vec<PathBuf> = Vec::new();
    if let Ok(entries) = fs::read_dir(&cdp_root) {
        for entry in entries.flatten() {
            let db = entry.path().join("ActivitiesCache.db");
            if db.exists() { db_paths.push(db); }
        }
    }

    for db_path in db_paths {
        let temp = format!("{}.tl_tmp", db_path.to_string_lossy());
        if fs::copy(&db_path, &temp).is_err() { continue; }
        if let Ok(conn) = Connection::open_with_flags(&temp, OpenFlags::SQLITE_OPEN_READ_ONLY) {
            let q = "SELECT AppId, AppActivityId, DisplayText FROM Activity LIMIT 20000";
            if let Ok(mut stmt) = conn.prepare(q) {
                let _ = stmt.query_map([], |row| {
                    let app_id: String = row.get(0).unwrap_or_default();
                    let act_id: String = row.get(1).unwrap_or_default();
                    let display: String = row.get(2).unwrap_or_default();
                    Ok(format!("{} {} {}", app_id, act_id, display))
                }).map(|rows| {
                    for row in rows.flatten() {
                        if let Some(term) = contains_trigger(&row) {
                            report.add_finding("Windows Timeline", "ActivitiesCache.db", &row, &term);
                        }
                    }
                });
            }
        }
        let _ = fs::remove_file(&temp);
    }
}

// ─── 7. PREFETCH ─────────────────────────────────────────────────────────────

fn audit_prefetch(report: &mut AuditReport) {
    let dir = r"C:\Windows\Prefetch";
    if let Ok(entries) = fs::read_dir(dir) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            if let Some(term) = contains_trigger(&name) {
                report.add_finding("Prefetch", dir, &format!("Prefetch file: {}", name), &term);
            }
        }
    }
}

// ─── 8. NVIDIA ───────────────────────────────────────────────────────────────

fn audit_nvidia(report: &mut AuditReport) {
    let local = std::env::var("LOCALAPPDATA").unwrap_or_default();
    let programdata = std::env::var("PROGRAMDATA").unwrap_or_default();

    let dirs = [
        format!(r"{}\NVIDIA\NvBackend", local),
        format!(r"{}\NVIDIA Corporation\NvBackend", local),
        format!(r"{}\NVIDIA Corporation\NVIDIA GeForce Experience", local),
        format!(r"{}\NVIDIA Corporation", programdata),
        format!(r"{}\NVIDIA", programdata),
    ];
    for dir in &dirs {
        scan_dir_for_triggers(dir, report, "NVIDIA Logs", 3);
    }

    for path in &[
        format!(r"{}\NVIDIA\NvBackend\ApplicationOntology\data\applications.json", local),
        format!(r"{}\NVIDIA Corporation\NvBackend\ApplicationOntology\data\applications.json", local),
    ] {
        if let Ok(content) = fs::read_to_string(path) {
            if let Some(term) = contains_trigger(&content) {
                report.add_finding("NVIDIA — App Database", path, "Match in NVIDIA applications.json", &term);
            }
        }
    }
}

// ─── 9. FILESYSTEM ───────────────────────────────────────────────────────────

fn audit_filesystem(report: &mut AuditReport) {
    let profile = std::env::var("USERPROFILE").unwrap_or_default();
    let appdata = std::env::var("APPDATA").unwrap_or_default();
    let local = std::env::var("LOCALAPPDATA").unwrap_or_default();

    // Depth 2 scans: standard user documents, desktop, downloads, and chat cache
    let deep_dirs = [
        format!(r"{}\Desktop", profile),
        format!(r"{}\Downloads", profile),
        format!(r"{}\Documents", profile),
        format!(r"{}\Videos", profile),
        format!(r"{}\Pictures", profile),
        format!(r"{}\discord\Local Storage\leveldb", appdata),
        format!(r"{}\Discord\Cache", local),
        format!(r"{}\Telegram Desktop\tdata", appdata),
        r"C:\Users\Public\Documents".to_string(),
        r"C:\Users\Public\Desktop".to_string(),
    ];
    for dir in &deep_dirs {
        scan_dir_for_triggers(dir, report, "Filesystem", 2);
    }

    // Depth 1 scans: root drive and application directories (catching C:\Cheats, ProgramData\Bloody7, etc. in milliseconds)
    let shallow_dirs = [
        r"C:\".to_string(),
        r"C:\ProgramData".to_string(),
        format!(r"{}\AppData\Roaming", profile),
        format!(r"{}\AppData\Local", profile),
        r"C:\Program Files".to_string(),
        r"C:\Program Files (x86)".to_string(),
    ];
    for dir in &shallow_dirs {
        scan_dir_for_triggers(dir, report, "Filesystem", 1);
    }
}

// ─── 10. TEMP + LOGS ─────────────────────────────────────────────────────────

fn audit_temp_and_logs(report: &mut AuditReport) {
    let temp = std::env::var("TEMP").unwrap_or_default();
    scan_dir_for_triggers(&temp, report, "Temp Files", 1);
    scan_dir_for_triggers(r"C:\Windows\Temp", report, "Temp Files", 1);

    // Windows Event Log filenames
    if let Ok(entries) = fs::read_dir(r"C:\Windows\System32\winevt\Logs") {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            if let Some(term) = contains_trigger(&name) {
                report.add_finding("Windows Event Logs", r"C:\Windows\System32\winevt\Logs", &format!("Log: {}", name), &term);
            }
        }
    }

    // PowerShell history
    let ps_hist = format!(r"{}\Microsoft\Windows\PowerShell\PSReadLine\ConsoleHost_history.txt",
        std::env::var("APPDATA").unwrap_or_default());
    if let Ok(content) = fs::read_to_string(&ps_hist) {
        for line in content.lines() {
            if let Some(term) = contains_trigger(line) {
                report.add_finding("PowerShell History", &ps_hist, &format!("Command: {}", line), &term);
            }
        }
    }

    // Crash dumps
    let crash_dir = format!(r"{}\CrashDumps", std::env::var("LOCALAPPDATA").unwrap_or_default());
    scan_dir_for_triggers(&crash_dir, report, "Crash Dumps", 1);
}

// ─── 11. DNS CACHE ──────────────────────────────────────────────────────────

fn audit_dns_cache(report: &mut AuditReport) {
    let output = match std::process::Command::new("ipconfig")
        .args(["/displaydns"])
        .output()
    {
        Ok(o) => String::from_utf8_lossy(&o.stdout).to_string(),
        Err(_) => return,
    };
    for line in output.lines() {
        let trimmed = line.trim();
        // "Record Name . . . . . : domain.com" (English) or Russian locale equivalent
        if let Some(colon) = trimmed.find(':') {
            let label = trimmed[..colon].replace(['.', ' '], "").to_lowercase();
            if label.contains("recordname") || label.contains("имязаписи") {
                let domain = trimmed[colon + 1..].trim();
                if !domain.is_empty() {
                    if let Some(term) = contains_trigger(domain) {
                        report.add_finding("DNS Cache", "ipconfig /displaydns",
                            &format!("Cached DNS: {}", domain), &term);
                    }
                }
            }
        }
    }
}

// ─── 12. RUNNING PROCESSES & STARTUP ────────────────────────────────────────

fn audit_processes_and_startup(report: &mut AuditReport) {
    // (a) Running processes via tasklist
    if let Ok(output) = std::process::Command::new("tasklist")
        .args(["/FO", "CSV", "/V"])
        .output()
    {
        let text = String::from_utf8_lossy(&output.stdout);
        for line in text.lines().skip(1) {
            if let Some(term) = contains_trigger(line) {
                let image = line.split(',').next().unwrap_or("").trim_matches('"');
                report.add_finding("Running Processes", "tasklist /V",
                    &format!("Process: {}", image), &term);
            }
        }
    }

    // (b) Task Scheduler
    if let Ok(output) = std::process::Command::new("schtasks")
        .args(["/query", "/fo", "CSV", "/v"])
        .output()
    {
        let text = String::from_utf8_lossy(&output.stdout);
        for line in text.lines().skip(1) {
            if let Some(term) = contains_trigger(line) {
                let task = line.split(',').nth(1).unwrap_or("").trim_matches('"');
                report.add_finding("Scheduled Tasks", "schtasks /query",
                    &format!("Task: {}", task), &term);
            }
        }
    }

    // (c) Startup folder
    let appdata = std::env::var("APPDATA").unwrap_or_default();
    let startup_dir = format!(r"{}\Microsoft\Windows\Start Menu\Programs\Startup", appdata);
    if let Ok(entries) = fs::read_dir(&startup_dir) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            if let Some(term) = contains_trigger(&name) {
                report.add_finding("Startup Folder", &startup_dir,
                    &format!("Startup item: {}", name), &term);
            }
        }
    }
}

// ─── 13. BROWSER DOWNLOAD HISTORY ───────────────────────────────────────────

fn audit_browser_downloads(report: &mut AuditReport) {
    // Chromium "History" DB contains a "downloads" table; Firefox "places.sqlite" has moz_annos
    let mut db_list = find_browser_databases("History");
    db_list.extend(find_browser_databases("places.sqlite"));

    for (profile_label, db_path) in db_list {
        let temp = format!("{}.dl_tmp", &db_path);
        if fs::copy(&db_path, &temp).is_err() { continue; }

        if let Ok(conn) = Connection::open_with_flags(&temp, OpenFlags::SQLITE_OPEN_READ_ONLY) {
            // Chromium downloads table
            if let Ok(mut stmt) = conn.prepare(
                "SELECT target_path, tab_url, total_bytes FROM downloads ORDER BY start_time DESC LIMIT 50000"
            ) {
                let _ = stmt.query_map([], |row| {
                    let target: String = row.get(0).unwrap_or_default();
                    let url: String = row.get(1).unwrap_or_default();
                    let bytes: i64 = row.get(2).unwrap_or(0);
                    Ok((target, url, bytes))
                }).map(|rows| {
                    for (target, url, bytes) in rows.flatten() {
                        let combined = format!("{} {}", target, url);
                        if let Some(term) = contains_trigger(&combined) {
                            report.add_finding("Browser Downloads",
                                &format!("{} — Downloads", profile_label),
                                &format!("File: {} | URL: {} | Size: {} bytes", target, url, bytes),
                                &term);
                        }
                    }
                });
            }

            // Firefox downloads via moz_annos join
            if let Ok(mut stmt) = conn.prepare(
                "SELECT p.url, a.content FROM moz_annos a \
                 JOIN moz_places p ON a.place_id = p.id \
                 WHERE a.anno_attribute_id IN \
                   (SELECT id FROM moz_anno_attributes WHERE name LIKE '%download%') \
                 LIMIT 50000"
            ) {
                let _ = stmt.query_map([], |row| {
                    let url: String = row.get(0).unwrap_or_default();
                    let content: String = row.get(1).unwrap_or_default();
                    Ok((url, content))
                }).map(|rows| {
                    for (url, content) in rows.flatten() {
                        let combined = format!("{} {}", url, content);
                        if let Some(term) = contains_trigger(&combined) {
                            report.add_finding("Browser Downloads",
                                &format!("{} — Firefox Downloads", profile_label),
                                &format!("URL: {} | Meta: {}", url, content),
                                &term);
                        }
                    }
                });
            }
        }
        let _ = fs::remove_file(&temp);
    }
}

// ─── 14. EVENT LOG CLEARING (EVENT ID 104 / 1102) ───────────────────────────

fn audit_event_log_clearing(report: &mut AuditReport) {
    // Event ID 104 in System  = "The ... log file was cleared"
    // Event ID 1102 in Security = "The audit log was cleared"
    let checks = [("System", "104"), ("Security", "1102")];
    for (log_name, event_id) in &checks {
        let query_arg = format!("/q:*[System[EventID={}]]", event_id);
        let output = match std::process::Command::new("wevtutil")
            .args(["qe", log_name, &query_arg, "/f:text", "/c:50"])
            .output()
        {
            Ok(o) => String::from_utf8_lossy(&o.stdout).to_string(),
            Err(_) => continue,
        };
        if output.trim().is_empty() { continue; }
        // Extract "Date:" lines to count clearing events
        let mut dates: Vec<String> = Vec::new();
        for line in output.lines() {
            let t = line.trim();
            if t.starts_with("Date:") || t.contains("TimeCreated") {
                dates.push(t.to_string());
            }
        }
        if !dates.is_empty() {
            report.add_finding("Event Log Clearing",
                &format!("Windows Event Log — {}", log_name),
                &format!("Event ID {} — {} clearing event(s): {}",
                    event_id, dates.len(),
                    dates.iter().take(5).cloned().collect::<Vec<_>>().join(" | ")),
                "log cleared");
        }
    }
}

// ─── 15. RECYCLE BIN ────────────────────────────────────────────────────────

fn audit_recycle_bin(report: &mut AuditReport) {
    let recycle_root = Path::new(r"C:\$Recycle.Bin");
    if !recycle_root.exists() { return; }

    let mut total_items = 0u64;

    if let Ok(sid_dirs) = fs::read_dir(recycle_root) {
        for sid_entry in sid_dirs.flatten() {
            if !sid_entry.path().is_dir() { continue; }
            if let Ok(items) = fs::read_dir(sid_entry.path()) {
                for item in items.flatten() {
                    total_items += 1;
                    let name = item.file_name().to_string_lossy().to_string();
                    if let Some(term) = contains_trigger(&name) {
                        report.add_finding("Recycle Bin",
                            &sid_entry.path().to_string_lossy(),
                            &format!("Deleted item: {}", name), &term);
                    }
                }
            }
        }
    }

    if total_items == 0 {
        report.add_finding("Recycle Bin", r"C:\$Recycle.Bin",
            "Recycle Bin is completely empty — possible pre-check cleanup", "cleaner");
    }
}

// ─── 16. USB DEVICE HISTORY ─────────────────────────────────────────────────

fn audit_usb_history(report: &mut AuditReport) {
    let hklm = RegKey::predef(HKEY_LOCAL_MACHINE);

    // USBSTOR — mass storage devices (flash drives, external HDDs)
    if let Ok(stor_key) = hklm.open_subkey(r"SYSTEM\CurrentControlSet\Enum\USBSTOR") {
        for device_class in stor_key.enum_keys().flatten() {
            if let Ok(class_key) = stor_key.open_subkey(&device_class) {
                for serial in class_key.enum_keys().flatten() {
                    let friendly: String = class_key.open_subkey(&serial)
                        .and_then(|k| k.get_value("FriendlyName")
                            .or_else(|_| k.get_value("DeviceDesc")))
                        .unwrap_or_default();
                    let full = format!("{} {} {}", device_class, serial, friendly);
                    if let Some(term) = contains_trigger(&full) {
                        report.add_finding("USB Device History",
                            r"HKLM\SYSTEM\CurrentControlSet\Enum\USBSTOR",
                            &format!("USB: {} | Serial: {} | Name: {}",
                                device_class, serial, friendly),
                            &term);
                    }
                }
            }
        }
    }

    // USB — general devices (HID spoofers, Arduino Leonardo, etc.)
    if let Ok(usb_key) = hklm.open_subkey(r"SYSTEM\CurrentControlSet\Enum\USB") {
        for vid_pid in usb_key.enum_keys().flatten() {
            if let Some(term) = contains_trigger(&vid_pid) {
                report.add_finding("USB Device History",
                    r"HKLM\SYSTEM\CurrentControlSet\Enum\USB",
                    &format!("USB VID/PID: {}", vid_pid), &term);
            }
        }
    }
}

// ─── 17. INSTALLED PROGRAMS (Add/Remove) ────────────────────────────────────

fn audit_installed_programs(report: &mut AuditReport) {
    fn scan_uninstall(report: &mut AuditReport, root: RegKey, path: &str) {
        if let Ok(key) = root.open_subkey(path) {
            for sub in key.enum_keys().flatten() {
                if let Ok(app) = key.open_subkey(&sub) {
                    let name: String = app.get_value("DisplayName").unwrap_or_default();
                    let loc: String = app.get_value("InstallLocation").unwrap_or_default();
                    let pub_: String = app.get_value("Publisher").unwrap_or_default();
                    let combined = format!("{} {} {} {}", sub, name, loc, pub_);
                    if let Some(term) = contains_trigger(&combined) {
                        report.add_finding("Installed Programs",
                            &format!("{}\\{}", path, sub),
                            &format!("{} | Publisher: {} | Path: {}", name, pub_, loc),
                            &term);
                    }
                }
            }
        }
    }
    scan_uninstall(report, RegKey::predef(HKEY_LOCAL_MACHINE),
        r"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall");
    scan_uninstall(report, RegKey::predef(HKEY_LOCAL_MACHINE),
        r"SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall");
    scan_uninstall(report, RegKey::predef(HKEY_CURRENT_USER),
        r"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall");
}

// ─── 18A. GAME FILES (Steam libraries) ──────────────────────────────────────

fn audit_game_files(report: &mut AuditReport) {
    let hkcu = RegKey::predef(HKEY_CURRENT_USER);
    let mut game_roots: Vec<PathBuf> = Vec::new();

    // Discover Steam library folders
    if let Ok(steam_key) = hkcu.open_subkey(r"Software\Valve\Steam") {
        let steam_path: String = steam_key.get_value("SteamPath").unwrap_or_default();
        if !steam_path.is_empty() {
            let primary = Path::new(&steam_path).join("steamapps").join("common");
            if primary.exists() { game_roots.push(primary); }
            // Additional libraries from libraryfolders.vdf
            let vdf = Path::new(&steam_path).join("steamapps").join("libraryfolders.vdf");
            if let Ok(content) = fs::read_to_string(&vdf) {
                for line in content.lines() {
                    if line.trim().starts_with("\"path\"") {
                        if let Some(val) = line.split('"').nth(3) {
                            let lib = Path::new(val).join("steamapps").join("common");
                            if lib.exists() && !game_roots.contains(&lib) {
                                game_roots.push(lib);
                            }
                        }
                    }
                }
            }
        }
    }

    // Scan each game folder (depth 1 — root files only)
    for root in &game_roots {
        if let Ok(games) = fs::read_dir(root) {
            for game_entry in games.flatten() {
                if !game_entry.path().is_dir() { continue; }
                let game_name = game_entry.file_name().to_string_lossy().to_string();
                if let Ok(files) = fs::read_dir(game_entry.path()) {
                    for file_entry in files.flatten() {
                        let name = file_entry.file_name().to_string_lossy().to_string();
                        if let Some(term) = contains_trigger(&name) {
                            report.add_finding("Game Files",
                                &format!("Steam — {}", game_name),
                                &format!("File: {}", name), &term);
                        }
                    }
                }
            }
        }
    }
}

// ─── 18B. MEDIA RECORDINGS (Screenshots, ShadowPlay, AMD ReLive) ───────────

fn audit_media_recordings(report: &mut AuditReport) {
    let profile = std::env::var("USERPROFILE").unwrap_or_default();

    // Video directories (ShadowPlay, OBS, AMD ReLive)
    for dir in &[
        format!(r"{}\Videos", profile),
        format!(r"{}\Videos\Radeon ReLive", profile),
    ] {
        if let Ok(entries) = fs::read_dir(dir) {
            for entry in entries.flatten() {
                let name = entry.file_name().to_string_lossy().to_string();
                if let Some(term) = contains_trigger(&name) {
                    report.add_finding("Video Recordings", dir,
                        &format!("Recording: {}", name), &term);
                }
                // One level deeper for game-named subdirectories
                if entry.path().is_dir() {
                    if let Ok(subs) = fs::read_dir(entry.path()) {
                        for sub in subs.flatten() {
                            let sub_name = sub.file_name().to_string_lossy().to_string();
                            if let Some(term) = contains_trigger(&sub_name) {
                                report.add_finding("Video Recordings",
                                    &entry.path().to_string_lossy(),
                                    &format!("Recording: {}", sub_name), &term);
                            }
                        }
                    }
                }
            }
        }
    }

    // Steam screenshots (userdata/<id>/760/remote/)
    let hkcu = RegKey::predef(HKEY_CURRENT_USER);
    if let Ok(steam_key) = hkcu.open_subkey(r"Software\Valve\Steam") {
        let steam_path: String = steam_key.get_value("SteamPath").unwrap_or_default();
        if !steam_path.is_empty() {
            let userdata = Path::new(&steam_path).join("userdata");
            if let Ok(users) = fs::read_dir(&userdata) {
                for user in users.flatten() {
                    let ss_dir = user.path().join("760").join("remote");
                    if ss_dir.exists() {
                        scan_dir_for_triggers(
                            &ss_dir.to_string_lossy(), report, "Steam Screenshots", 2);
                    }
                }
            }
        }
    }

    // Pictures\Screenshots
    scan_dir_for_triggers(
        &format!(r"{}\Pictures\Screenshots", profile), report, "Screenshots", 1);
}



// ─── 19. TRAY ICONS HISTORY ─────────────────────────────────────────────────

fn audit_tray_icons(report: &mut AuditReport) {
    let hkcu = RegKey::predef(HKEY_CURRENT_USER);
    if let Ok(tray_key) = hkcu.open_subkey(r"Software\Classes\Local Settings\Software\Microsoft\Windows\CurrentVersion\TrayNotify") {
        if let Ok(blob) = tray_key.get_raw_value("IconStreams") {
            let bytes = blob.bytes;
            // The blob contains ROT13 encoded UTF-16LE strings (or just UTF-16LE strings depending on Windows version).
            // We'll extract any printable UTF-16LE sequence of length >= 5.
            let mut current_string = String::new();
            let mut i = 0;
            while i + 1 < bytes.len() {
                let w = u16::from_le_bytes([bytes[i], bytes[i+1]]);
                if w >= 32 && w <= 126 { // basic ASCII printable
                    current_string.push(w as u8 as char);
                } else if w > 126 && w < 0xD800 { // basic unicode
                    if let Some(c) = char::from_u32(w as u32) {
                        current_string.push(c);
                    } else {
                        if current_string.len() >= 5 {
                            check_tray_string(&current_string, report);
                        }
                        current_string.clear();
                    }
                } else {
                    if current_string.len() >= 5 {
                        check_tray_string(&current_string, report);
                    }
                    current_string.clear();
                }
                i += 2;
            }
            if current_string.len() >= 5 {
                check_tray_string(&current_string, report);
            }
        }
    }
}

fn check_tray_string(s: &str, report: &mut AuditReport) {
    // Tray icons are sometimes ROT13 encoded.
    let decoded = decode_rot13(s);
    if let Some(term) = contains_trigger(&decoded) {
        report.add_finding("System Tray Icons", "HKCU\\...\\TrayNotify\\IconStreams",
            &format!("Tray Icon Path: {}", decoded), &term);
    } else if let Some(term) = contains_trigger(s) {
        report.add_finding("System Tray Icons", "HKCU\\...\\TrayNotify\\IconStreams",
            &format!("Tray Icon Path: {}", s), &term);
    }
}

// ─── 20. SOCIAL APPS (DISCORD & TELEGRAM) ───────────────────────────────────

fn audit_social_apps(report: &mut AuditReport) {
    let appdata = std::env::var("APPDATA").unwrap_or_default();
    let profile = std::env::var("USERPROFILE").unwrap_or_default();

    // Telegram Downloads
    let t_down = format!(r"{}\Downloads\Telegram Desktop", profile);
    scan_dir_for_triggers(&t_down, report, "Telegram Downloads", 2);

    // Discord LevelDB / Local Storage
    let discord_ldb = format!(r"{}\discord\Local Storage\leveldb", appdata);
    if let Ok(entries) = fs::read_dir(&discord_ldb) {
        for entry in entries.flatten() {
            let path = entry.path();
            if path.is_file() {
                let ext = path.extension().unwrap_or_default().to_string_lossy().to_lowercase();
                if ext == "ldb" || ext == "log" {
                    // Read file as bytes and search for printable ASCII strings since LevelDB is binary
                    if let Ok(bytes) = fs::read(&path) {
                        let mut current_string = String::new();
                        for &b in &bytes {
                            if b >= 32 && b <= 126 {
                                current_string.push(b as char);
                            } else {
                                if current_string.len() >= 5 {
                                    if let Some(term) = contains_trigger(&current_string) {
                                        report.add_finding("Discord Cache",
                                            &path.to_string_lossy(),
                                            &format!("Cached text: {}", current_string),
                                            &term);
                                    }
                                }
                                current_string.clear();
                            }
                        }
                    }
                }
            }
        }
    }
}

// ─── UTILITY: RECURSIVE DIR SCANNER ─────────────────────────────────────────

// ─── UTILITY: RECURSIVE DIR SCANNER ─────────────────────────────────────────

fn scan_dir_for_triggers(dir: &str, report: &mut AuditReport, category: &str, max_depth: u32) {
    scan_recursive(Path::new(dir), report, category, max_depth, 0);
}

fn scan_recursive(dir: &Path, report: &mut AuditReport, category: &str, max_depth: u32, depth: u32) {
    if depth > max_depth { return; }
    let entries = match fs::read_dir(dir) { Ok(e) => e, Err(_) => return };

    for entry in entries.flatten() {
        let path = entry.path();
        let name = entry.file_name().to_string_lossy().to_string();
        let name_lc = name.to_lowercase();

        if let Some(term) = contains_trigger(&name) {
            report.add_finding(
                category,
                &dir.to_string_lossy(),
                &format!("{}: {}", if path.is_dir() { "Folder" } else { "File" }, name),
                &term,
            );
        }

        if path.is_dir() {
            // Check against blacklisted folder names specifically
            for &f_pat in BLACKLISTED_FOLDERS {
                if name_lc == f_pat || name_lc.contains(&format!("-{}", f_pat)) || name_lc.contains(&format!("{}-", f_pat)) || name_lc.contains(&format!("_{}", f_pat)) || name_lc.contains(&format!("{}_", f_pat)) {
                    if contains_trigger(&name).is_none() {
                        report.add_finding(
                            category,
                            &path.to_string_lossy(),
                            &format!("Blacklisted Folder: {}", name),
                            f_pat,
                        );
                    }
                    break;
                }
            }
            scan_recursive(&path, report, category, max_depth, depth + 1);
        } else {
            let ext = path.extension().and_then(|e| e.to_str()).unwrap_or("").to_lowercase();
            
            // Check against blacklisted file extensions
            for &(bad_ext, desc) in BLACKLISTED_EXTENSIONS {
                if ext == bad_ext {
                    if bad_ext == "sys" {
                        let path_str = path.to_string_lossy().to_lowercase();
                        if path_str.contains("temp") || path_str.contains("download") || path_str.contains("desktop") || path_str.contains("public") || path_str.contains("appdata") {
                            report.add_finding(category, &path.to_string_lossy(), &format!("Suspicious Driver Location: {} ({})", name, desc), &format!(".{} driver", bad_ext));
                        }
                    } else if contains_trigger(&name).is_none() {
                        report.add_finding(category, &path.to_string_lossy(), &format!("Blacklisted Extension: {} ({})", name, desc), &format!(".{} file", bad_ext));
                    }
                    break;
                }
            }

            let text_exts = ["txt", "log", "json", "xml", "ini", "cfg", "yaml", "toml",
                             "lua", "ahk", "py", "js", "bat", "ps1", "cmd", "ct"];
            if text_exts.contains(&ext.as_str()) {
                if let Ok(meta) = fs::metadata(&path) {
                    if meta.len() < 2_097_152 {
                        if let Ok(content) = fs::read_to_string(&path) {
                            for line in content.lines().take(1000) {
                                if let Some(term) = contains_trigger(line) {
                                    report.add_finding(
                                        category,
                                        &path.to_string_lossy(),
                                        &format!("Content: {}", line.trim()),
                                        &term,
                                    );
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

// ─── 21. NTFS USN JOURNAL FORENSICS ──────────────────────────────────────────

fn audit_usn_journal(report: &mut AuditReport) {
    let output = std::process::Command::new("cmd")
        .args(["/C", "fsutil usn queryjournal C:"])
        .output();

    match output {
        Ok(out) => {
            let stdout = String::from_utf8_lossy(&out.stdout);
            let stderr = String::from_utf8_lossy(&out.stderr);
            if !out.status.success() || stderr.contains("error") || stdout.contains("is not active") {
                report.add_finding(
                    "USN Journal Forensics",
                    "C:\\$Extend\\$UsnJrnl",
                    "USN Journal is inactive, deleted or query failed (Anti-forensic cleanup attempt)",
                    "usn_journal_disabled",
                );
            } else {
                if let Ok(read_out) = std::process::Command::new("cmd")
                    .args(["/C", "fsutil usn readjournal C: csv"])
                    .output()
                {
                    let csv_str = String::from_utf8_lossy(&read_out.stdout);
                    for line in csv_str.lines().take(5000) {
                        let line_lc = line.to_lowercase();
                        if line_lc.contains(".lua") || line_lc.contains(".ahk") || line_lc.contains(".amc") || line_lc.contains(".brm") || line_lc.contains(".ct") {
                            if let Some(term) = contains_trigger(line) {
                                report.add_finding(
                                    "USN Journal — Deleted File Trace",
                                    "C:\\$Extend\\$UsnJrnl:$J",
                                    &format!("Deleted Macro/Cheat Record: {}", line.trim()),
                                    &term,
                                );
                            }
                        }
                    }
                }
            }
        }
        Err(_) => {
            report.add_finding(
                "USN Journal Forensics",
                "C:\\$Extend\\$UsnJrnl",
                "Unable to query NTFS USN Journal status",
                "usn_query_error",
            );
        }
    }
}

// ─── 22. DEEP WINDOWS FORENSIC ARTIFACTS ─────────────────────────────────────

fn audit_deep_artifacts(report: &mut AuditReport) {
    let hklm = RegKey::predef(HKEY_LOCAL_MACHINE);

    let services_path = r"SYSTEM\CurrentControlSet\Services";
    if let Ok(services_key) = hklm.open_subkey(services_path) {
        for name_res in services_key.enum_keys().flatten() {
            let name_lc = name_res.to_lowercase();
            let bad_drivers = ["interception", "hidhide", "vjoy", "capcom", "gdrv", "kdmapper", "drvmap", "winring0", "inpout32"];
            for &d in &bad_drivers {
                if matches_word_boundary(&name_lc, d) || name_lc == d {
                    report.add_finding(
                        "Deep Windows Artifacts — Driver Services",
                        &format!("HKLM\\{}\\{}", services_path, name_res),
                        &format!("Registered Kernel Driver / Service: {}", name_res),
                        &name_res,
                    );
                    break;
                }
            }
        }
    }

    let shim_path = r"SYSTEM\CurrentControlSet\Control\Session Manager\AppCompatCache";
    if let Ok(shim_key) = hklm.open_subkey(shim_path) {
        if let Ok(val) = shim_key.get_raw_value("AppCompatCache") {
            let data_str = String::from_utf8_lossy(&val.bytes);
            if let Some(term) = contains_trigger(&data_str) {
                report.add_finding(
                    "Deep Windows Artifacts — ShimCache",
                    &format!("HKLM\\{}", shim_path),
                    "Found binary trace in AppCompatCache binary blob",
                    &term,
                );
            }
        }
    }
}

// ─── 23. TIMELINE EVIDENCE FUSION ─────────────────────────────────────────────

fn correlate_timeline_evidence(report: &mut AuditReport) {
    let mut term_vectors: HashMap<String, HashSet<String>> = HashMap::new();

    // Map non-whitelisted findings to find correlated traces
    for finding in &report.findings {
        if finding.score == 0 || finding.score_reason.contains("Whitelisted") {
            continue;
        }
        let term = finding.matched_term.to_lowercase();
        term_vectors
            .entry(term)
            .or_default()
            .insert(finding.category.clone());
    }

    for (term, vectors) in &term_vectors {
        if vectors.len() >= 2 && term != "periph_manager" && term != "sakurabot" && term != "script" && term != "scripts" {
            let vector_list: Vec<String> = vectors.iter().cloned().collect();
            let reason = format!(
                "Score 100: Multi-Vector Correlation Boost (Verified across {} vectors: {})",
                vector_list.len(),
                vector_list.join(", ")
            );

            // Unsuppress and upgrade non-whitelisted findings matching this correlated term to 100/100 CRITICAL
            for finding in &mut report.findings {
                if finding.score > 0 && !finding.score_reason.contains("Whitelisted") && finding.matched_term.to_lowercase() == *term {
                    finding.suppressed = false;
                    finding.score = 100;
                    finding.severity = FindingSeverity::Critical;
                    finding.score_reason = reason.clone();
                }
            }

            // Add synthesized correlation finding directly to report with guaranteed 100 score
            report.findings.push(AuditFinding {
                category: "Timeline Evidence Fusion".to_string(),
                source: "Correlated Multi-Vector Audit".to_string(),
                detail: format!(
                    "CRITICAL GUARANTEED: Term '{}' verified across {} independent system vectors: [{}]",
                    term,
                    vector_list.len(),
                    vector_list.join(" | ")
                ),
                matched_term: term.clone(),
                severity: FindingSeverity::Critical,
                suppressed: false,
                suppress_reason: String::new(),
                score: 100,
                score_reason: format!("Score 100: Multi-Vector Correlation Boost across {} vectors", vector_list.len()),
            });
        }
    }
}
