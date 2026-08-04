/// pc_auditor — Standalone forensic scan binary (TEST MODE ONLY)
/// Run:  cargo run --bin pc_auditor --release
///       cargo run --bin pc_auditor --release -- --out report.txt
/// Output: prints ALL findings to console + optionally to a file.
/// Zero modifications are made to the system.

use std::io::{self, BufWriter, Write};
use std::fs::File;
use std::time::Instant;
use std::env;

#[path = "../sys_auditor.rs"]
mod sys_auditor;

use sys_auditor::{run_full_audit, FindingSeverity};

const W: usize = 100; // line width

fn main() {
    let args: Vec<String> = env::args().collect();

    // Parse --out <filename> argument
    let out_path = args.windows(2)
        .find(|w| w[0] == "--out" || w[0] == "-o")
        .map(|w| w[1].clone());

    // Decide writers: always stdout, optionally a file too
    let mut file_writer: Option<BufWriter<File>> = out_path.as_ref()
        .and_then(|p| File::create(p).ok())
        .map(BufWriter::new);

    macro_rules! out {
        ($($arg:tt)*) => {{
            let s = format!($($arg)*);
            println!("{}", s);
            if let Some(ref mut f) = file_writer {
                writeln!(f, "{}", s).ok();
            }
        }};
    }

    let _div  = "─".repeat(W);
    let ddiv = "═".repeat(W);

    out!("\n{}", ddiv);
    out!("  🔍  PC FORENSIC AUDITOR — TEST MODE  (Read-Only · Zero Modifications)");
    out!("  All findings are for review only. Nothing is deleted or changed.");
    if let Some(ref p) = out_path {
        out!("  📄  Saving full report to: {}", p);
    }
    out!("{}\n", ddiv);

    let start = Instant::now();
    let report = run_full_audit(&mut |msg| {
        let s = format!("  {}", msg);
        println!("{}", s);
        if let Some(ref mut f) = file_writer {
            writeln!(f, "{}", s).ok();
        }
    });
    let elapsed = start.elapsed();

    // ─── SUMMARY ──────────────────────────────────────────────────────────
    out!("\n{}", ddiv);
    out!("  📊  SCAN SUMMARY");
    out!("{}", ddiv);

    let real   = report.real_findings();
    let supp   = report.suppressed_findings();
    let crit   = report.critical_count();
    let moder  = real.iter().filter(|f| f.severity == FindingSeverity::Moderate).count();
    let info   = real.iter().filter(|f| f.severity == FindingSeverity::Info).count();

    out!("");
    out!("  CONFIRMED FINDINGS  : {:>5}", report.total());
    out!("  🔴 CRITICAL         : {:>5}   (direct cheat/macro references)", crit);
    out!("  🟡 MODERATE         : {:>5}   (indirect tools, communities)", moder);
    out!("  🔵 INFO             : {:>5}   (own project traces to clean)", info);
    out!("  ⚪ SUPPRESSED       : {:>5}   (whitelisted false positives)", report.total_suppressed());
    out!("  Scan Duration       : {:.2?}", elapsed);

    // Summary by category
    let mut by_cat: Vec<(String, usize)> = report.summary_by_category().into_iter().collect();
    by_cat.sort_by(|a, b| b.1.cmp(&a.1));
    if !by_cat.is_empty() {
        out!("\n  {} Findings by Category {}", "─".repeat(3), "─".repeat(W - 25));
        for (cat, count) in &by_cat {
            out!("  {:<55} {:>4} finding(s)", cat, count);
        }
    }

    // ─── CONFIRMED FINDINGS ───────────────────────────────────────────────
    out!("\n{}", ddiv);
    out!("  ✅  CONFIRMED FINDINGS  ({} total)", report.total());
    out!("{}", ddiv);

    if real.is_empty() {
        out!("\n  No confirmed findings. System is clean.\n");
    } else {
        let mut sorted: Vec<&sys_auditor::AuditFinding> = real.iter().copied().collect();
        sorted.sort_by(|a, b| {
            let sev = |s: &FindingSeverity| match s { FindingSeverity::Critical => 0, FindingSeverity::Moderate => 1, FindingSeverity::Info => 2 };
            sev(&a.severity).cmp(&sev(&b.severity)).then(a.category.cmp(&b.category))
        });

        let mut current_cat = String::new();
        for (idx, f) in sorted.iter().enumerate() {
            if f.category != current_cat {
                out!("\n  ▶  {}", f.category.to_uppercase());
                out!("  {}", "─".repeat(70));
                current_cat = f.category.clone();
            }
            let sev_tag = match f.severity {
                FindingSeverity::Critical => "🔴 CRITICAL",
                FindingSeverity::Moderate => "🟡 MODERATE",
                FindingSeverity::Info     => "🔵 INFO    ",
            };
            out!("  [{:>4}] {} | term: \"{}\" | Score: {}/100", idx + 1, sev_tag, f.matched_term, f.score);
            out!("         Score  : {}", f.score_reason);
            out!("         Source : {}", f.source);
            out!("         Detail : {}", safe_truncate(&f.detail, 280));
            out!("");
        }
    }

    // ─── SUPPRESSED FINDINGS ──────────────────────────────────────────────
    out!("{}", ddiv);
    out!("  ⚪  SUPPRESSED / WHITELISTED  ({} entries — false positives)", report.total_suppressed());
    out!("{}", ddiv);
    out!("  Filtered by domain/source whitelist or low confidence score (< 50).");
    out!("  Review them if you want to verify the filtering is correct.\n");

    if supp.is_empty() {
        out!("  (none)\n");
    } else {
        let mut sorted_supp: Vec<&sys_auditor::AuditFinding> = supp.iter().copied().collect();
        sorted_supp.sort_by(|a, b| a.category.cmp(&b.category));

        let mut current_cat = String::new();
        for (idx, f) in sorted_supp.iter().enumerate() {
            if f.category != current_cat {
                out!("\n  ▷  {}", f.category.to_uppercase());
                out!("  {}", "─".repeat(70));
                current_cat = f.category.clone();
            }
            out!("  [{:>4}] term: \"{}\" | suppressed by: {}", idx + 1, f.matched_term, f.suppress_reason);
            if f.score > 0 {
                out!("         Score  : {}/100 ({})", f.score, f.score_reason);
            }
            out!("         Source : {}", f.source);
            out!("         Detail : {}", safe_truncate(&f.detail, 220));
            out!("");
        }
    }

    // ─── FOOTER ───────────────────────────────────────────────────────────
    out!("{}", ddiv);
    out!("  ⚠️   TEST MODE — No files, registry entries, or databases were modified.");
    if let Some(ref p) = out_path {
        out!("  📄  Full report saved to: {}", p);
    } else {
        out!("  💡  Tip: run with  --out report.txt  to save the full report to a file.");
    }
    out!("{}\n", ddiv);

    if let Some(ref mut f) = file_writer {
        f.flush().ok();
    }
}

/// Safe Unicode truncation — won't panic on multibyte chars
fn safe_truncate(s: &str, max_bytes: usize) -> String {
    if s.len() <= max_bytes {
        return s.to_string();
    }
    let boundary = s.char_indices()
        .map(|(i, _)| i)
        .take_while(|&i| i <= max_bytes)
        .last()
        .unwrap_or(0);
    format!("{}…", &s[..boundary])
}
