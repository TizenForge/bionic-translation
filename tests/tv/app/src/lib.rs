use results::Suite;
use slint::{ComponentHandle, ModelRc, Timer, TimerMode, VecModel};
use std::cell::RefCell;
use std::fs::{self, File, TryLockError};
use std::path::PathBuf;
use std::rc::Rc;
use std::time::{Duration, Instant};
use tizenforge_app::{AppControl, Application};

mod results;

slint::include_modules!();

tizenforge_app::app_main!(main);

const POLL: Duration = Duration::from_millis(250);
/// The .NET host needs about a second before the runner takes its lock, and about ten seconds with root.
const START: Duration = Duration::from_secs(30);

type Error = Box<dyn std::error::Error>;

struct Run {
    data: PathBuf,
    resource: PathBuf,
    package: String,
    suites: Vec<Suite>,
    launched: Instant,
    /// The runner took its lock after the launch.
    seen: bool,
    running: bool,
    error: Option<String>,
}

impl Run {
    fn locked(&self) -> bool {
        File::open(self.data.join("runner.lock")).is_ok_and(|file| matches!(file.try_lock(), Err(TryLockError::WouldBlock)))
    }

    /// Starts the runner with the suites that tests/tv/run.py asks for, or else with the suites of the package.
    fn start(&mut self) {
        if let Err(error) = self.launch() {
            log::error!("bionic-tests: {error}");
            self.error = Some(error.to_string());
            self.running = false;
        }
    }

    fn launch(&mut self) -> Result<(), Error> {
        let suites = self.data.join("suites");
        self.error = None;
        if !self.locked() {
            if fs::rename(self.data.join("request"), &suites).is_err() {
                fs::copy(self.resource.join("suites"), &suites)?;
            }
            // run.py writes this file to select the runner with root.
            let runner = if fs::remove_file(self.data.join("as-root")).is_ok() { "root" } else { "runner" };
            for entry in fs::read_dir(&self.data)?.flatten() {
                if entry.path().extension().is_some_and(|extension| extension == "txt") {
                    fs::remove_file(entry.path())?;
                }
            }
            AppControl::new(format!("{}.{runner}", self.package)).send_launch_request()?;
        }
        self.suites = fs::read_to_string(suites)?
            .lines()
            .filter_map(|line| line.split_whitespace().next())
            .filter(|name| !name.starts_with('#'))
            .map(|name| Suite::new(&self.data, name))
            .collect();
        (self.launched, self.seen, self.running) = (Instant::now(), false, true);
        Ok(())
    }

    fn update(&mut self) {
        // The order matters: the runner writes its last line before it unlocks the file.
        let locked = self.locked();
        for suite in &mut self.suites {
            suite.update();
        }
        self.seen |= locked;
        if !self.running || locked {
            return;
        }
        if self.suites.iter().all(|suite| suite.end.is_some()) {
            self.running = false;
            log::info!("bionic-tests: finished");
        } else if self.seen || self.launched.elapsed() > START {
            self.running = false;
            self.error = Some("The runner stopped before the end".into());
        }
    }

    fn row(&self, suite: &Suite) -> Row {
        let state = match (&suite.end, suite.started) {
            (Some(_), _) if suite.succeeded() => State::Passed,
            (Some(_), _) => State::Failed,
            (None, Some(_)) if self.running => State::Running,
            (None, Some(_)) => State::Failed,
            (None, None) => State::Waiting,
        };
        Row {
            name: suite.name.as_str().into(),
            state,
            passed: count(suite.passed),
            failed: count(suite.failures.len()),
            skipped: count(suite.skipped),
            total: count(if suite.end.is_some() { suite.done() } else { suite.total.max(suite.done()) }),
            time: time(suite.seconds()).into(),
            last: suite.last.as_str().into(),
            status: suite.end.as_ref().map_or("", |end| &end.status).into(),
        }
    }

    fn show(&self, ui: &App) {
        let rows: Vec<Row> = self.suites.iter().map(|suite| self.row(suite)).collect();
        let last = count(rows.len()).max(1) - 1;
        if ui.get_follow()
            && let Some(current) = rows.iter().rposition(|row| row.state != State::Waiting)
        {
            ui.set_current(count(current));
        }
        ui.set_current(ui.get_current().clamp(0, last));
        let selected = self.suites.get(ui.get_current() as usize);
        let failures = selected.map_or(&[][..], |suite| &suite.failures);
        if (ui.get_shown_suite(), ui.get_shown_failures()) != (ui.get_current(), count(failures.len())) {
            let rows: Vec<FailureRow> = failures
                .iter()
                .map(|failure| FailureRow { name: failure.name.as_str().into(), reason: failure.reason.as_str().into() })
                .collect();
            ui.set_failures(ModelRc::new(VecModel::from(rows)));
            ui.set_shown_suite(ui.get_current());
            ui.set_shown_failures(count(failures.len()));
        }
        ui.set_overall(match (&self.error, self.running) {
            (Some(_), _) => State::Failed,
            (None, true) => State::Running,
            (None, false) if self.suites.iter().all(Suite::succeeded) => State::Passed,
            (None, false) => State::Failed,
        });
        ui.set_message(self.error.as_deref().unwrap_or_default().into());
        ui.set_time(time(self.suites.iter().map(Suite::seconds).sum()).into());
        ui.set_rows(ModelRc::new(VecModel::from(rows)));
    }
}

fn count(number: usize) -> i32 {
    i32::try_from(number).unwrap_or(i32::MAX)
}

fn time(seconds: f32) -> String {
    if seconds < 60.0 { format!("{seconds:.1} s") } else { format!("{}:{:02} min", seconds as u32 / 60, seconds as u32 % 60) }
}

fn main(app: &Application) -> Result<(), Error> {
    tizenforge_slint::init(app)?;
    let folders = app.directory_info();
    let mut run = Run {
        data: folders.data,
        resource: folders.resource,
        package: app.package_id().to_string(),
        suites: Vec::new(),
        launched: Instant::now(),
        seen: false,
        running: false,
        error: None,
    };
    run.start();
    let run = Rc::new(RefCell::new(run));
    let ui = App::new()?;
    run.borrow().show(&ui);

    let weak = ui.as_weak();
    let shown = run.clone();
    ui.on_changed_suite(move || {
        if let Some(ui) = weak.upgrade() {
            shown.borrow().show(&ui);
        }
    });
    let weak = ui.as_weak();
    let restarted = run.clone();
    ui.on_run(move || {
        let mut run = restarted.borrow_mut();
        if !run.running {
            run.start();
            if let Some(ui) = weak.upgrade() {
                ui.set_follow(true);
                run.show(&ui);
            }
        }
    });
    ui.on_quit(|| {
        let _ = slint::quit_event_loop();
    });
    let timer = Timer::default();
    let weak = ui.as_weak();
    timer.start(TimerMode::Repeated, POLL, move || {
        let mut run = run.borrow_mut();
        if run.running {
            run.update();
            if let Some(ui) = weak.upgrade() {
                run.show(&ui);
            }
        }
    });
    ui.run()?;
    Ok(())
}
