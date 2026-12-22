#!/usr/bin/env python3
"""Runs the tests on the TV, gets the results and prints a summary.

A suite is pthread_wait, libc_abi, linker, cts, proof_qemu, proof_uep, program, bench_pthread, bench_math or bench_dlopen. An argument can have a label and options in one string:
    run.py                                                        all suites of the package
    run.py linker "cts:time --gtest_filter=time.*"                two suites
    run.py "cts:all --gtest_color=no -j4 --gtest_filter=-*Death*" the CTS without the list of expected tests
    run.py --root "cts:root --gtest_filter=*ptrace*"              a suite as root
    run.py bench_pthread "bench_dlopen 20 /path/on/the/TV/lib.so" the benchmarks
"""

import argparse
import hashlib
import io
import os
import re
import subprocess
import sys
import tarfile
import time
from pathlib import Path

PACKAGE = "io.github.tizenforge.bionic-tests"
DATA = f"/home/owner/apps_rw/{PACKAGE}/data"
# The launcher names an app process "DN_" and the last 12 characters of the app ID. The test children keep this name.
RUNNERS = "DN_(" + "|".join(f"{PACKAGE}.{app}"[-12:].replace(".", r"\.") for app in ("runner", "root")) + ")"
HERE = Path(__file__).resolve().parent
TEST = re.compile(r"\[\s*(OK|SKIPPED|FAILED|TIMEOUT)\s*\] (\S+) \(\d+ ms")
PLAIN = re.compile(r"(ok|FAIL)\s+(\S+)")


def remote(command, **options):
    ssh = ["ssh", "-o", "BatchMode=yes", f"root@{os.environ['TV_HOST']}", command]
    return subprocess.run(ssh, check=True, stdout=subprocess.PIPE, **options).stdout


def build():
    flake = ["nix", "build", "--no-link", "--print-out-paths", str(HERE)]
    folder = subprocess.run(flake, check=True, stdout=subprocess.PIPE, text=True).stdout.strip()
    return Path(folder) / f"{PACKAGE}.tpk"


def install(package):
    digest = hashlib.sha256(package.read_bytes()).hexdigest()
    installed = remote(f"[ -d /opt/usr/apps/{PACKAGE} ] && cat {DATA}/build || true", text=True).strip()
    if installed != digest:
        subprocess.run(["tizenforge", "install", str(package)], check=True, stdout=sys.stderr)
        remote(f"echo {digest} > {DATA}/build")


def start(suites, window, root):
    stop = f"for app in {PACKAGE} {PACKAGE}.runner {PACKAGE}.root; do app_launcher -k $app; done >/dev/null 2>&1; sleep 1"
    # app_launcher stops the host of the root runner, but not the runner. Its children also keep the lock.
    stop += f"; ls -l /proc/[0-9]*/fd 2>/dev/null | awk -F/ '/^.proc/ {{ pid = $3 }} /{PACKAGE}.data.runner.lock$/ {{ print pid }}' | sort -u | while read pid; do kill -9 $pid; done"
    remote(f"{stop}; cd {DATA}; rm -f *.txt request suites as-root dump")
    if suites or not window:
        text = "\n".join(suites) if suites else (HERE / "suites").read_text()
        name = "request" if window else "suites"
        remote(f"cat > {DATA}/{name} && chown owner:users {DATA}/{name}", input=text.encode() + b"\n")
    if root and window:
        remote(f"touch {DATA}/as-root && chown owner:users {DATA}/as-root")
    runner = f"{PACKAGE}.root" if root else f"{PACKAGE}.runner"
    remote(f"app_launcher -s {PACKAGE if window else runner} >/dev/null")


def serve_as_root():
    """Does two things that only root can do. The kernel waits 21 seconds after each crash for a line with the type of the core file, and 0 is none. The limit of 4096 open files is too low for the CTS, and Android has 32768."""
    serve = (
        "while :; do echo '0 SIGABRT tests' > /proc/coredump_control; sleep 0.1; done & crashes=$!; "
        f"while :; do for p in $(pgrep -x '{RUNNERS}'); do prlimit --pid $p --nofile=32768:32768 2>/dev/null; done; sleep 0.5; done & "
        "cat > /dev/null; kill $crashes $!"
    )
    ssh = ["ssh", "-o", "BatchMode=yes", f"root@{os.environ['TV_HOST']}", serve]
    return subprocess.Popen(ssh, stdin=subprocess.PIPE)


def wait(limit):
    """Waits until the runner releases its lock."""
    progress = (
        f"cd {DATA}; grep -q \":$(stat -c %i runner.lock 2>/dev/null || echo none) \" /proc/locks && echo runs || echo stopped; "
        "for f in *.txt; do [ -f \"$f\" ] && echo \"${f%.txt} $(grep -acE '^(\\[ +OK|ok )' \"$f\") $(grep -acE '^(\\[ +FAILED.* ms|FAIL )' \"$f\")\"; done; true"
    )
    begin, seen = time.monotonic(), False
    while time.monotonic() - begin < limit:
        state, *lines = remote(progress, text=True).splitlines()
        if lines and sys.stderr.isatty():
            name, passed, failed = lines[-1].split(" ")
            print(f"\r\033[K{name}: {passed} passed, {failed} failed, {time.monotonic() - begin:.0f} s", end="", file=sys.stderr, flush=True)
        seen |= state == "runs"
        if state == "stopped" and (seen or time.monotonic() - begin > 30):
            break
        time.sleep(2)
    else:
        print("\nthe time limit ended", file=sys.stderr)
    if sys.stderr.isatty():
        print("\r\033[K", end="", file=sys.stderr)


def pull(out):
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob("*.txt"):
        old.unlink()
    archive = remote(f"cd {DATA} && tar czf - $(ls *.txt *.log suites 2>/dev/null)")
    with tarfile.open(fileobj=io.BytesIO(archive)) as files:
        files.extractall(out, filter="data")


def load(path):
    """Gives the state and the messages of each test, and the last line of the suite."""
    tests, messages, result, user = {}, [], "no result", "?"
    for line in path.read_text(errors="replace").splitlines():
        match = TEST.match(line) or PLAIN.match(line)
        if match:
            state = match[1].upper()
            tests.setdefault(match[2], ("FAILED" if state in ("FAIL", "TIMEOUT") else state, messages))
            messages = []
        elif line.startswith("result="):
            result = line.removeprefix("result=")
        elif line.startswith("user="):
            user = line.removeprefix("user=")
        elif line.startswith("[ RUN"):
            messages = []
        elif line.strip() and not line.startswith(("bionic linker:", "symbol may need", "[")) and " hooked symbol " not in line:
            messages.append(line.strip())
    return tests, messages, f"{result} user={user}"


def report(out):
    order = [line.split()[0] for line in (out / "suites").read_text().splitlines() if line.strip() and not line.startswith("#")]
    good, details = True, []
    print(f"{'suite':<20}{'passed':>8}{'failed':>8}{'skipped':>9}  result")
    for name in order:
        path = out / f"{name}.txt"
        tests, messages, result = load(path) if path.exists() else ({}, [], "not started")
        states = [state for state, _ in tests.values()]
        good &= result.startswith("exit 0 ")
        print(f"{name:<20}{states.count('OK'):>8}{states.count('FAILED'):>8}{states.count('SKIPPED'):>9}  {result}")
        details += [(name, test, text) for test, (state, text) in tests.items() if state == "FAILED"]
        if not states:
            details.append((name, "output", messages[-20:]))
        elif not result.startswith("exit 0 ") and "FAILED" not in states:
            details.append((name, "suite", messages[-5:]))
    for name, test, text in details:
        print(f"\n{name}: {test}")
        for line in text[:20]:
            print(f"    {line[:200]}")
    return good


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("suites", nargs="*", help="a suite with its options")
    parser.add_argument("--out", type=Path, default=Path("tv-results"), help="the folder for the results (default %(default)s)")
    parser.add_argument("--tpk", type=Path, help="use this package and do not build")
    parser.add_argument("--no-window", action="store_true", help="start only the runner and leave the screen as it is")
    parser.add_argument("--root", action="store_true", help="run the suites as root")
    parser.add_argument("--limit", type=int, default=3600, help="the time limit in seconds (default %(default)s)")
    parser.add_argument("--report", action="store_true", help="print the summary of the folder --out and do not use the TV")
    options = parser.parse_args()
    if not options.report:
        if "TV_HOST" not in os.environ:
            parser.error("set TV_HOST to the address of the TV")
        if os.environ.get("TIZENFORGE_LOCK") != str(os.getppid()):
            os.execvp("tizenforge", ["tizenforge", "lock", "--", sys.executable, *sys.argv])
        install(options.tpk or build())
        with serve_as_root() as server:
            start(options.suites, not options.no_window, options.root)
            wait(options.limit)
            server.stdin.close()
        pull(options.out)
    sys.exit(not report(options.out))


if __name__ == "__main__":
    main()
