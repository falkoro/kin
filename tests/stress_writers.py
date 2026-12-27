"""Many kin processes writing to one folder at the same moment, over and over.
Counts every write that said "applied" but isn't in the right file, or isn't in
the journal.

    python3 tests/stress_writers.py build/kin [--runs 200] [--writers 12] [--parallel 20] [--server] [--apart]

Not part of ctest: a lost write is rare, so it takes many runs to see one. What
goes wrong also depends on the disk: btrfs can leave a file that is being
replaced out of a listing, tmpfs doesn't, so point TMPDIR at a real disk. Every
folder is a throwaway one. A write refused with a clear error is counted apart;
it isn't lost. With --server a third of the writes go through kin serve on the
same folder, the others straight to the files. With --apart a third of them have
a cache folder of their own, as a service or another container would."""

import argparse
import collections
import concurrent.futures
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import time

PEOPLE = {"p-aaaa": "Noor Example", "p-bbbb": "Sam Sample"}


def command(i, who):
    """The write number i, and the text it must leave in the person's file."""
    text = f"Message {i} of many"
    if i % 4 == 1:
        return ["follow-up", who, "2027-01-10", text], f"- [ ] 2027-01-10 {text} "
    if i % 4 == 3:
        return ["fact", who, f"Key {i}", text], f"- Key {i}: {text} "
    return ["log", who, text, "--type", "note"], f"note: {text} "


def run(kin, writers, server, apart, number):
    """One folder, `writers` processes at once. Returns what became of each write."""
    with tempfile.TemporaryDirectory(prefix="kin-stress-") as tmp:
        root = pathlib.Path(tmp)
        people, journal = root / "Kin/people", root / "Kin/.kin/changes-test.jsonl"
        people.mkdir(parents=True)
        for id, name in PEOPLE.items():
            (people / f"{id}.md").write_text(f"---\nid: {id}\nname: {name}\n---\n\n## Next\n\n## Facts\n\n## Timeline\n\n## Notes\n")
        env = {"PATH": os.environ["PATH"], "HOME": str(root), "KIN_DIR": str(root / "Kin"), "KIN_HOST": "test",
               "KIN_TODAY": "2026-12-14", "LANG": "C.UTF-8"}
        remote, serving = env, None
        if server:
            home = root / "client"
            (home / ".config/kin").mkdir(parents=True)
            token = subprocess.run([kin, "token", "add", "laptop", "--data", tmp], env=env, capture_output=True, text=True, check=True).stdout.strip()
            serving = subprocess.Popen([kin, "serve", "--data", tmp, "--port", "0"], env=env, stdout=subprocess.PIPE, text=True)
            address = next(line.split()[-1] for line in serving.stdout if line.startswith("Listening on"))
            (home / ".config/kin/kin.toml").write_text(f'[server]\nurl = "{address}"\n')
            remote = {**env, "HOME": str(home), "KIN_TOKEN": token}
        elif apart:
            remote = {**env, "XDG_CACHE_HOME": str(root / "another cache")}
        try:
            plan = [(list(PEOPLE)[i % 3 == 2], *command(i, list(PEOPLE)[i % 3 == 2])) for i in range(writers)]
            started = [subprocess.Popen([kin, *args, "--json"], env=remote if i % 3 == 0 else env, stdin=subprocess.DEVNULL,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                       for i, (_, args, _) in enumerate(plan)]
            ended = [(p, *p.communicate(timeout=60)) for p in started]
        finally:
            if serving:
                serving.terminate()
                serving.communicate()
        logged = {json.loads(line)["id"] for line in (journal.read_text().splitlines() if journal.exists() else [])}
        counts, notes = collections.Counter(), []
        for i, ((who, args, text), (p, out, err)) in enumerate(zip(plan, ended)):
            answer = json.loads(out) if out.strip() else {}
            in_file, in_journal = text in (people / f"{who}.md").read_text(), answer.get("change") in logged
            if p.returncode == 0 and answer.get("status") == "applied":
                what = "kept" if in_file and in_journal else "LOST from the " + ("journal" if in_file else "file" if in_journal else "file and the journal")
            else:
                what = "WRITTEN, but the command said it wasn't" if in_file else "refused"
            counts[what] += 1
            if what != "kept":
                notes.append(f"run {number}, {args[0]} {i}: {what}; exit {p.returncode}, said: {answer.get('echo') or answer.get('reason') or err.strip()}")
        extra = sorted(p.name for p in people.glob("*.md") if p.stem not in PEOPLE)
        if extra:
            notes.append(f"run {number}: people made by mistake: {', '.join(extra)}")
        return counts, notes


def main():
    options = argparse.ArgumentParser()
    options.add_argument("kin")
    for name, default in (("--runs", 200), ("--writers", 12), ("--parallel", 20)):
        options.add_argument(name, type=int, default=default)
    options.add_argument("--server", action="store_true")
    options.add_argument("--apart", action="store_true")
    o = options.parse_args()
    began, total, hurt = time.monotonic(), collections.Counter(), 0
    with concurrent.futures.ThreadPoolExecutor(o.parallel) as pool:
        for counts, notes in pool.map(lambda n: run(os.path.abspath(o.kin), o.writers, o.server, o.apart, n), range(o.runs)):
            total += counts
            hurt += any(what not in ("kept", "refused") for what in counts)
            for note in notes:
                print(note, flush=True)
    print(f"{o.runs} runs of {o.writers} writers in {time.monotonic() - began:.0f} s: {hurt} runs lost something. "
          + ", ".join(f"{what}: {n}" for what, n in sorted(total.items())))
    return 1 if hurt else 0


if __name__ == "__main__":
    sys.exit(main())
