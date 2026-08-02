use std::io::{self, Write};

use serde_json::{json, Value};

pub fn run(token: Option<&str>) {
    let token = token.map(str::to_owned).or_else(|| {
        print!("Telegram bot token (leave empty for local demo): ");
        let _ = io::stdout().flush();
        let mut value = String::new();
        io::stdin().read_line(&mut value).ok()?;
        (!value.trim().is_empty()).then(|| value.trim().to_string())
    });
    match token { Some(token) => run_telegram(&token), None => run_local_demo() }
}

fn run_local_demo() {
    println!("SakuraBot local demo. Commands: /start, /help, /info. Type exit to stop.");
    loop {
        print!("You: "); let _ = io::stdout().flush();
        let mut input = String::new();
        if io::stdin().read_line(&mut input).is_err() { break; }
        let text = input.trim();
        if matches!(text, "exit" | "quit") { break; }
        println!("Bot: {}", reply_for(text));
    }
}

fn run_telegram(token: &str) {
    println!("SakuraBot Telegram service started. Press Ctrl+C to stop.");
    let api = format!("https://api.telegram.org/bot{token}");
    let mut offset: i64 = 0;
    loop {
        let response = ureq::get(&format!("{api}/getUpdates"))
            .query("timeout", "25")
            .query("offset", &offset.to_string())
            .call();
        let Ok(response) = response else { eprintln!("Telegram polling failed; retrying."); continue; };
        let Ok(body) = response.into_json::<Value>() else { continue; };
        for update in body.get("result").and_then(Value::as_array).into_iter().flatten() {
            offset = update.get("update_id").and_then(Value::as_i64).map(|id| id + 1).unwrap_or(offset);
            let Some(message) = update.get("message") else { continue; };
            let Some(chat_id) = message.get("chat").and_then(|chat| chat.get("id")).and_then(Value::as_i64) else { continue; };
            let text = message.get("text").and_then(Value::as_str).unwrap_or_default();
            let _ = ureq::post(&format!("{api}/sendMessage")).send_json(json!({"chat_id": chat_id, "text": reply_for(text)}));
        }
    }
}

fn reply_for(text: &str) -> &'static str {
    match text.trim() {
        "/start" | "/help" => "SakuraBot is online. Commands: /start, /help, /info.",
        "/info" => "SakuraBot educational assistant, native Rust edition.",
        _ => "Message received.",
    }
}
