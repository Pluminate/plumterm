//! Which AI CLI is running in a pane, and the command that brings its conversation back.
//!
//! Claude Code records each running process in `~/.claude/sessions/<pid>.json`, so its exact
//! conversation is resumed by id. The other tools only offer "the latest one".

use std::path::{Path, PathBuf};

const TOOLS: [&str; 4] = ["claude", "codex", "agy", "opencode"];

/// Flags worth repeating on restore, per tool: (on/off flags, flags taking a value).
/// Everything else (positional prompts, old session ids) is dropped.
fn flags(tool: &str) -> (&'static [&'static str], &'static [&'static str]) {
    match tool {
        "claude" => (
            &["--dangerously-skip-permissions", "--allow-dangerously-skip-permissions", "--verbose", "--chrome"],
            &["--model", "--permission-mode", "--add-dir", "--settings", "--agent", "--effort"],
        ),
        "codex" => (
            &["--yolo", "--full-auto", "--dangerously-bypass-approvals-and-sandbox"],
            &["--model", "-m", "--add-dir", "--profile", "--sandbox", "--ask-for-approval"],
        ),
        "agy" => (
            &["--dangerously-skip-permissions", "--sandbox"],
            &["--model", "--mode", "--add-dir", "--settings", "--agent", "--effort", "--project"],
        ),
        _ => (&["--auto", "--standalone"], &["--server"]),
    }
}

/// True for one-shot and service invocations, which have no chat to reopen.
fn is_non_interactive(tool: &str, args: &[String]) -> bool {
    let has = |f: &[&str]| args.iter().any(|a| f.contains(&a.as_str()));
    let first = |c: &[&str]| args.first().is_some_and(|a| c.contains(&a.as_str()));
    match tool {
        "claude" => has(&["-p", "--print"]),
        "codex" => first(&["exec", "mcp", "app-server", "login"]),
        "agy" => has(&["-p", "--print", "--prompt"]),
        _ => first(&["run", "serve", "service", "acp", "api", "auth", "mcp"]),
    }
}

/// The value following any of `names` (or given as `name=value`), if it looks like a session id.
fn session_arg<'a>(args: &'a [String], names: &[&str]) -> Option<&'a str> {
    let mut it = args.iter();
    while let Some(a) = it.next() {
        let value = match a.split_once('=') {
            Some((k, v)) if names.contains(&k) => Some(v),
            _ if names.contains(&a.as_str()) => it.next().map(String::as_str),
            _ => continue,
        };
        return value.filter(|v| is_session_id(v) && !v.starts_with('-'));
    }
    None
}

fn file_stem(arg: &str) -> &str {
    let name = arg.rsplit(['/', '\\']).next().unwrap_or(arg);
    name.strip_suffix(".js").or_else(|| name.strip_suffix(".exe")).unwrap_or(name)
}

/// The tool named by `argv`, and the arguments that follow it. Handles `node /path/to/gemini ...`.
fn find_tool(argv: &[String]) -> Option<(&'static str, &[String])> {
    let tool = |a: &str| TOOLS.iter().copied().find(|t| *t == file_stem(a));
    let first = argv.first()?;
    if let Some(t) = tool(first) { return Some((t, &argv[1..])); }
    if !matches!(file_stem(first), "node" | "bun") { return None; }
    let i = 1 + argv[1..].iter().position(|a| !a.starts_with('-'))?;
    Some((tool(&argv[i])?, &argv[i + 1..]))
}

fn quote(s: &str) -> String {
    let plain = !s.is_empty() && s.chars().all(|c| c.is_ascii_alphanumeric() || "-_./=:@".contains(c));
    if plain { s.to_string() } else { format!("'{}'", s.replace('\'', "'\\''")) }
}

fn carried_flags(tool: &str, args: &[String]) -> Vec<String> {
    let (bare, with_value) = flags(tool);
    let mut out = Vec::new();
    let mut it = args.iter();
    while let Some(a) = it.next() {
        if bare.contains(&a.as_str()) {
            out.push(a.clone());
        } else if with_value.contains(&a.as_str()) {
            if let Some(v) = it.next() { out.push(a.clone()); out.push(quote(v)); }
        } else if a.split_once('=').is_some_and(|(k, _)| with_value.contains(&k)) {
            out.push(quote(a));
        }
    }
    out
}

fn is_session_id(s: &str) -> bool {
    s.len() >= 8 && s.chars().all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_')
}

/// The conversation claude process `pid` is in, if it has been written to disk (i.e. can be resumed).
fn claude_session_id(claude_dir: &Path, pid: u32) -> Option<String> {
    let text = std::fs::read_to_string(claude_dir.join("sessions").join(format!("{pid}.json"))).ok()?;
    let v: serde_json::Value = serde_json::from_str(&text).ok()?;
    let id = v.get("sessionId")?.as_str().filter(|s| is_session_id(s))?;
    let transcript = format!("{id}.jsonl");
    std::fs::read_dir(claude_dir.join("projects")).ok()?
        .flatten()
        .any(|project| project.path().join(&transcript).is_file())
        .then(|| id.to_string())
}

/// Shell command that restores the AI session run by process `pid` with `argv`; None for other programs.
pub fn restore_command(argv: &[String], pid: u32, claude_dir: &Path) -> Option<String> {
    let (tool, args) = find_tool(argv)?;
    if is_non_interactive(tool, args) { return None; }
    let mut cmd = vec![tool.to_string()];
    cmd.extend(carried_flags(tool, args));
    let pair = |a: &str, b: &str| vec![a.to_string(), b.to_string()];
    let resume = match tool {
        "claude" => claude_session_id(claude_dir, pid).map_or_else(Vec::new, |id| pair("--resume", &id)),
        // `resume --last` and `--continue` pick the latest conversation; keep an id if one was typed.
        "codex" => pair("resume", session_arg(args, &["resume"]).unwrap_or("--last")),
        "agy" => session_arg(args, &["--conversation", "--resume", "-r"])
            .map_or_else(|| vec!["--continue".into()], |id| pair("--conversation", id)),
        _ => session_arg(args, &["--session", "-s"]).map_or_else(|| vec!["--continue".into()], |id| pair("--session", id)),
    };
    cmd.extend(resume);
    Some(cmd.join(" "))
}

pub fn claude_dir() -> PathBuf {
    match std::env::var("CLAUDE_CONFIG_DIR") {
        Ok(d) if !d.is_empty() => PathBuf::from(d),
        _ => PathBuf::from(std::env::var("HOME").unwrap_or_else(|_| ".".into())).join(".claude"),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::store::test_dir;

    fn argv(s: &str) -> Vec<String> { s.split(' ').map(String::from).collect() }

    fn fake_claude(tag: &str) -> PathBuf {
        let d = test_dir(tag);
        std::fs::create_dir_all(d.join("sessions")).unwrap();
        std::fs::create_dir_all(d.join("projects/-tmp")).unwrap();
        for (pid, id) in [(1, "aaaaaaaa-1111"), (2, "bbbbbbbb-2222"), (3, "cccccccc-3333")] {
            std::fs::write(d.join(format!("sessions/{pid}.json")), format!(r#"{{"sessionId":"{id}"}}"#)).unwrap();
            if pid != 3 { std::fs::write(d.join(format!("projects/-tmp/{id}.jsonl")), "{}").unwrap(); }
        }
        d
    }

    #[test]
    fn claude_resumes_the_conversation_of_that_process() {
        let d = fake_claude("ai-claude");
        let a = argv("claude --dangerously-skip-permissions --resume old-id-00 fix the bug");
        assert_eq!(restore_command(&a, 1, &d).unwrap(), "claude --dangerously-skip-permissions --resume aaaaaaaa-1111");
        assert_eq!(restore_command(&argv("claude -c"), 2, &d).unwrap(), "claude --resume bbbbbbbb-2222");
    }

    #[test]
    fn claude_without_a_transcript_starts_fresh() {
        let d = fake_claude("ai-fresh");
        assert_eq!(restore_command(&argv("claude --model opus"), 3, &d).unwrap(), "claude --model opus");
        assert_eq!(restore_command(&argv("claude"), 99, &d).unwrap(), "claude");
    }

    #[test]
    fn other_tools_resume_the_latest_session() {
        let d = PathBuf::from("/nonexistent");
        let run = |s: &str| restore_command(&argv(s), 1, &d);
        assert_eq!(run("/usr/local/bin/codex --yolo").unwrap(), "codex --yolo resume --last");
        assert_eq!(run("codex resume 0198c0de-abcd").unwrap(), "codex resume 0198c0de-abcd");
        assert_eq!(run("agy --sandbox fix-it").unwrap(), "agy --sandbox --continue");
        assert_eq!(run("agy -r abcdef12-34").unwrap(), "agy --conversation abcdef12-34");
        assert_eq!(run("opencode --auto").unwrap(), "opencode --auto --continue");
        assert_eq!(run("node /x/bin/opencode -s ses_0abc123").unwrap(), "opencode --session ses_0abc123");
        for other in ["opencode serve --service", "codex exec do-it", "claude -p hi", "gemini", "node server.js", "vim claude.md"] {
            assert!(run(other).is_none(), "{other}");
        }
    }

    #[test]
    fn values_with_spaces_are_quoted() {
        let a = vec!["claude".to_string(), "--add-dir".into(), "/tmp/a b".into()];
        assert_eq!(restore_command(&a, 1, Path::new("/nonexistent")).unwrap(), "claude --add-dir '/tmp/a b'");
    }
}
