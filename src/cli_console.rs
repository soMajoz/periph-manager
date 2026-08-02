use std::io::{self, Write};
use std::path::Path;

use crate::bot_service;
use crate::macro_vault::MacroVault;
use crate::sara_engine::SaraScriptEngine;

pub fn print_standard_bot_help() {
    println!("Peripheral Manager / SakuraBot compatibility CLI");
    println!("Commands: start [--token TOKEN], status, mac, mac macro file <path>, mac macro dir <path>, mac delete <pack>, mac rust gen <script.lua>");
}

pub fn print_bot_status() { println!("Telegram service is started on demand with `start`; hardware status is available in the UI."); }

pub fn dispatch(args: &[String]) -> bool {
    match args.first().map(String::as_str) {
        Some("start") => { bot_service::run(args.windows(2).find(|item| item[0] == "--token").map(|item| item[1].as_str())); true }
        Some("status") => { print_bot_status(); true }
        Some("mac") if args.len() > 1 => { dispatch_macro(&args[1..]); true }
        _ => false,
    }
}

fn dispatch_macro(args: &[String]) {
    match (args.first().map(String::as_str), args.get(1).map(String::as_str)) {
        (Some("macro") | Some("-macro"), Some("file")) => import_file(args.get(2)),
        (Some("macro") | Some("-macro"), Some("dir")) => import_directory(args.get(2)),
        (Some("delete") | Some("-del"), _) => delete_pack(args.get(1)),
        (Some("rust") | Some("-rust"), Some("gen")) => validate_sara(args.get(2)),
        _ => print_standard_bot_help(),
    }
}

fn import_file(path: Option<&String>) { match path { Some(path) => show_import(MacroVault::import_file(Path::new(path))), None => println!("Path to .lua, .json or .amc file is required.") } }
fn import_directory(path: Option<&String>) { match path { Some(path) => show_import(MacroVault::import_directory(Path::new(path))), None => println!("Directory path is required.") } }
fn show_import(result: crate::macro_vault::VaultResult) { if result.success { println!("Imported {}: {}", result.pack_name, result.macros.join(", ")); } for error in result.errors { eprintln!("{error}"); } }
fn validate_sara(path: Option<&String>) { let Some(path) = path else { println!("SARA Lua file path is required."); return; }; let mut engine = SaraScriptEngine::new(); match engine.load_from_file(path) { Ok(message) => println!("{message}"), Err(error) => eprintln!("{error}") } }
fn delete_pack(pack: Option<&String>) { let Some(pack) = pack else { println!("Pack name is required."); return; }; print!("Delete '{pack}' from the local vault? [y/N]: "); let _ = io::stdout().flush(); let mut answer = String::new(); if io::stdin().read_line(&mut answer).is_ok() && matches!(answer.trim(), "y" | "Y" | "yes") { match MacroVault::delete_pack(pack) { Ok(files) => println!("Removed {} file(s).", files.len()), Err(error) => eprintln!("{error}") } } else { println!("Cancelled."); } }
