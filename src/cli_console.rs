use std::io::{self, Write};
use std::path::Path;

use crate::bot_service;
use crate::macro_vault::MacroVault;
use crate::profile_firmware::ProfileFirmware;

pub fn print_standard_bot_help() {
    println!("Peripheral Manager / SakuraBot compatibility CLI");
    println!("Commands: start [--token TOKEN], status, mac, mac macro file <path>, mac macro dir <path>, mac delete <pack>, profile validate <package.pmfw>, profile upload <port> <package.pmfw>, profile inspect <port>");
}

pub fn print_bot_status() {
    println!("Telegram service is started on demand with `start`; hardware status is available in the UI.");
}

pub fn dispatch(args: &[String]) -> bool {
    match args.first().map(String::as_str) {
        Some("start") => {
            bot_service::run(
                args.windows(2)
                    .find(|item| item[0] == "--token")
                    .map(|item| item[1].as_str()),
            );
            true
        }
        Some("status") => {
            print_bot_status();
            true
        }
        Some("mac") if args.len() > 1 => {
            dispatch_macro(&args[1..]);
            true
        }
        Some("profile") if args.len() > 2 && args[1] == "validate" => {
            validate_pmfw(args.get(2));
            true
        }
        Some("profile") if args.len() > 3 && args[1] == "upload" => {
            upload_pmfw(args.get(2), args.get(3));
            true
        }
        Some("profile") if args.len() > 2 && args[1] == "inspect" => {
            inspect_profile_runtime(args.get(2));
            true
        }
        _ => false,
    }
}

fn dispatch_macro(args: &[String]) {
    match (
        args.first().map(String::as_str),
        args.get(1).map(String::as_str),
    ) {
        (Some("macro") | Some("-macro"), Some("file")) => import_file(args.get(2)),
        (Some("macro") | Some("-macro"), Some("dir")) => import_directory(args.get(2)),
        (Some("delete") | Some("-del"), _) => delete_pack(args.get(1)),
        _ => print_standard_bot_help(),
    }
}

fn import_file(path: Option<&String>) {
    match path {
        Some(path) => show_import(MacroVault::import_file(Path::new(path))),
        None => println!("Path to .json or .amc file is required."),
    }
}
fn import_directory(path: Option<&String>) {
    match path {
        Some(path) => show_import(MacroVault::import_directory(Path::new(path))),
        None => println!("Directory path is required."),
    }
}
fn show_import(result: crate::macro_vault::VaultResult) {
    if result.success {
        println!(
            "Imported {}: {}",
            result.pack_name,
            result.macros.join(", ")
        );
    }
    for error in result.errors {
        eprintln!("{error}");
    }
}
fn validate_pmfw(path: Option<&String>) {
    let Some(path) = path else {
        println!("PMFW package path is required.");
        return;
    };
    match std::fs::read(path)
        .map_err(|error| error.to_string())
        .and_then(|bytes| {
            ProfileFirmware::parse(&bytes).map(|firmware| {
                format!(
                    "Validated {} PMFW profiles ({} bytes).",
                    firmware.profiles.len(),
                    bytes.len()
                )
            })
        }) {
        Ok(message) => println!("{message}"),
        Err(error) => eprintln!("{error}"),
    }
}
fn upload_pmfw(port: Option<&String>, path: Option<&String>) {
    let (Some(port), Some(path)) = (port, path) else {
        eprintln!("Controller port and PMFW package path are required.");
        return;
    };
    let outcome = (|| -> Result<String, String> {
        let bytes = std::fs::read(path).map_err(|error| error.to_string())?;
        let firmware = ProfileFirmware::parse(&bytes)?;
        let mut bus = crate::port_bus::BusInterface::create_instance();
        bus.attach(port)?;
        let result = (|| {
            let runtime = bus.runtime_status()?;
            if runtime.game != Some(crate::game_context::GameId::Rust) {
                bus.set_active_context(crate::game_context::ProtocolContext::Primary)?;
            }
            bus.save_profile_firmware_with_progress(&bytes, |completed, total| {
                eprint!("\rUploading PMFW: {completed}/{total} bytes");
                let _ = io::stderr().flush();
            })?;
            let stored = bus
                .load_profile_firmware()?
                .ok_or_else(|| "Controller did not retain the PMFW package.".to_string())?;
            if stored != bytes {
                return Err("Controller PMFW verification mismatch.".to_string());
            }
            Ok(format!(
                "Uploaded and verified {} profiles ({} bytes) on {port}.",
                firmware.profiles.len(),
                bytes.len()
            ))
        })();
        bus.detach();
        result
    })();
    eprintln!();
    match outcome {
        Ok(message) => println!("{message}"),
        Err(error) => eprintln!("{error}"),
    }
}
fn inspect_profile_runtime(port: Option<&String>) {
    let Some(port) = port else {
        eprintln!("Controller port is required.");
        return;
    };
    let outcome = (|| -> Result<String, String> {
        let mut bus = crate::port_bus::BusInterface::create_instance();
        bus.attach(port)?;
        let result = (|| {
            let runtime = bus.runtime_status()?;
            let params = bus.load_hot_parameters()?;
            Ok(format!(
                "game={} profile={} humanizer_enabled={} humanizer_strength={}",
                runtime.game.map(|game| game.as_wire()).unwrap_or("UNKNOWN"),
                runtime.active_profile,
                params
                    .get("humanizer_enabled")
                    .map(String::as_str)
                    .unwrap_or("missing"),
                params
                    .get("humanizer_strength")
                    .map(String::as_str)
                    .unwrap_or("missing"),
            ))
        })();
        bus.detach();
        result
    })();
    match outcome {
        Ok(message) => println!("{message}"),
        Err(error) => eprintln!("{error}"),
    }
}
fn delete_pack(pack: Option<&String>) {
    let Some(pack) = pack else {
        println!("Pack name is required.");
        return;
    };
    print!("Delete '{pack}' from the local vault? [y/N]: ");
    let _ = io::stdout().flush();
    let mut answer = String::new();
    if io::stdin().read_line(&mut answer).is_ok() && matches!(answer.trim(), "y" | "Y" | "yes") {
        match MacroVault::delete_pack(pack) {
            Ok(files) => println!("Removed {} file(s).", files.len()),
            Err(error) => eprintln!("{error}"),
        }
    } else {
        println!("Cancelled.");
    }
}
