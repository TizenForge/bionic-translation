use std::collections::HashSet;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::time::Instant;

pub struct Failure {
    pub name: String,
    pub reason: String,
}

/// The result of a suite from its output file, which grows while the suite runs.
pub struct Suite {
    pub name: String,
    pub passed: usize,
    pub skipped: usize,
    pub failures: Vec<Failure>,
    /// The number of tests that the suite selected, or 0 if it does not tell it.
    pub total: usize,
    pub last: String,
    pub started: Option<Instant>,
    pub end: Option<End>,
    path: PathBuf,
    offset: u64,
    partial: Vec<u8>,
    reason: String,
    failed: HashSet<String>,
}

pub struct End {
    pub status: String,
    pub seconds: f32,
}

impl Suite {
    pub fn new(data: &Path, name: &str) -> Suite {
        Suite {
            name: name.into(),
            passed: 0,
            skipped: 0,
            failures: Vec::new(),
            total: 0,
            last: String::new(),
            started: None,
            end: None,
            path: data.join(format!("{name}.txt")),
            offset: 0,
            partial: Vec::new(),
            reason: String::new(),
            failed: HashSet::new(),
        }
    }

    pub fn done(&self) -> usize {
        self.passed + self.skipped + self.failures.len()
    }

    pub fn seconds(&self) -> f32 {
        self.end.as_ref().map_or_else(|| self.started.map_or(0.0, |start| start.elapsed().as_secs_f32()), |end| end.seconds)
    }

    pub fn succeeded(&self) -> bool {
        self.end.as_ref().is_some_and(|end| end.status == "exit 0")
    }

    /// Reads the new part of the output file. Gives `true` if the result changed.
    pub fn update(&mut self) -> bool {
        let mut text = Vec::new();
        let Ok(mut file) = File::open(&self.path) else { return false };
        if file.seek(SeekFrom::Start(self.offset)).and_then(|_| file.read_to_end(&mut text)).is_err() {
            return false;
        }
        let first = self.started.is_none();
        self.started.get_or_insert_with(Instant::now);
        self.offset += text.len() as u64;
        self.partial.extend_from_slice(&text);
        let Some(end) = self.partial.iter().rposition(|byte| *byte == b'\n') else { return first };
        let rest = self.partial.split_off(end + 1);
        let lines = std::mem::replace(&mut self.partial, rest);
        for line in String::from_utf8_lossy(&lines).lines() {
            self.line(line);
        }
        true
    }

    fn line(&mut self, line: &str) {
        if let Some(result) = line.strip_prefix("result=") {
            let (status, seconds) = result.split_once(" seconds=").unwrap_or((result, "0"));
            self.end = Some(End { status: status.into(), seconds: seconds.parse().unwrap_or(0.0) });
            // The tests print the failure of a check before the suite ends.
            if !self.succeeded() && self.failures.is_empty() {
                let reason = std::mem::take(&mut self.reason);
                self.fail("suite", if reason.is_empty() { status } else { &reason });
            }
        } else if let Some(rest) = line.strip_prefix('[') {
            self.gtest_line(rest);
        } else if let Some(name) = line.strip_prefix("ok ") {
            self.pass(name.trim());
        } else if let Some(name) = line.strip_prefix("FAIL ") {
            let (name, status) = name.trim().split_once(' ').unwrap_or((name.trim(), ""));
            let reason = std::mem::take(&mut self.reason);
            self.fail(name, if reason.is_empty() { status } else { &reason });
        } else if is_reason(line) && self.reason.is_empty() {
            self.reason = line.trim().into();
        }
    }

    fn gtest_line(&mut self, rest: &str) {
        let Some((tag, text)) = rest.split_once(']') else { return };
        let text = text.trim();
        // The summary at the end has the same tags but no time.
        let test = text.rsplit_once(" (").filter(|(name, time)| time.contains(" ms") && !name.contains(' ')).map(|(name, _)| name);
        match (tag.trim(), test) {
            ("==========", _) => {
                if let Some(count) = text.strip_prefix("Running ").and_then(|text| text.split(' ').next()) {
                    self.total = count.parse().unwrap_or(0);
                }
            }
            ("RUN", _) => self.reason.clear(),
            ("OK", Some(name)) => self.pass(name),
            ("SKIPPED", Some(name)) => {
                self.skipped += 1;
                self.last = name.into();
            }
            ("FAILED" | "TIMEOUT", Some(name)) => {
                let reason = std::mem::take(&mut self.reason);
                self.fail(name, if tag.trim() == "TIMEOUT" { "timeout" } else { &reason });
            }
            _ => {}
        }
    }

    fn pass(&mut self, name: &str) {
        self.passed += 1;
        self.last = name.into();
        self.reason.clear();
    }

    fn fail(&mut self, name: &str, reason: &str) {
        if self.failed.insert(name.into()) {
            self.failures.push(Failure { name: name.into(), reason: reason.into() });
        }
        self.last = name.into();
        self.reason.clear();
    }
}

fn is_reason(line: &str) -> bool {
    line.contains("terminated by signal")
        || line.contains("exited with exitcode")
        || line.ends_with(": Failure")
        || line.starts_with("failed: ")
        || line.starts_with("suites: ")
        || line.starts_with("test_")
        || line.contains(" (errno ")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    fn suite(name: &str, text: &str) -> Suite {
        let mut suite = Suite::new(&std::env::temp_dir(), &format!("{name}-{}", std::process::id()));
        let mut file = File::create(&suite.path).unwrap();
        // Two parts that split a line.
        let (first, second) = text.split_at(text.len() / 2);
        file.write_all(first.as_bytes()).unwrap();
        suite.update();
        file.write_all(second.as_bytes()).unwrap();
        suite.update();
        std::fs::remove_file(&suite.path).unwrap();
        suite
    }

    fn failures(suite: &Suite) -> Vec<(&str, &str)> {
        suite.failures.iter().map(|failure| (failure.name.as_str(), failure.reason.as_str())).collect()
    }

    #[test]
    fn gtest() {
        let suite = suite(
            "gtest",
            "[==========] Running 4 tests from 2 test suites (4 jobs).\n\
             [ RUN      ] a.one\n[       OK ] a.one (3 ms)\n\
             [ RUN      ] a.two\na.two terminated by signal: Segmentation fault.\n[  FAILED  ] a.two (7 ms)\n\
             [ RUN      ] a.three\na.three killed because of timeout at 90000 ms.\n[  TIMEOUT ] a.three (90000 ms)\n\
             [ RUN      ] a.four\n[  SKIPPED ] a.four (1 ms)\n\
             [  FAILED  ] a.two\n[  SLOW    ] a.one (3 ms, exceeded 2 ms)\n\
             \nresult=exit 1 seconds=2.5\n",
        );
        assert_eq!((suite.total, suite.passed, suite.skipped), (4, 1, 1));
        assert_eq!(failures(&suite), [("a.two", "a.two terminated by signal: Segmentation fault."), ("a.three", "timeout")]);
        assert!(!suite.succeeded());
        assert_eq!(suite.seconds(), 2.5);
    }

    #[test]
    fn plain() {
        let good = suite("plain", "ok   load\nbionic linker: loaded x\nok   handles\n\nresult=exit 0 seconds=0.4\n");
        assert_eq!((good.passed, good.succeeded()), (2, true));
        let bad = suite("bad", "ok one\ntest_two:87: !x\nFAIL two (exit 1)\n\nresult=exit 1 seconds=1.0\n");
        assert_eq!(failures(&bad), [("two", "test_two:87: !x")]);
        let crash = suite("crash", "ok one\n\nresult=signal 11 seconds=1.0\n");
        assert_eq!(failures(&crash), [("suite", "signal 11")]);
    }
}
