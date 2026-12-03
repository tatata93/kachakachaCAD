"""Read-only coordination checks. Does not execute CAD, Git, publish, or delete."""
import argparse
import hashlib
import json
import re
import stat
import sys
from pathlib import Path, PurePosixPath

ROLES = {"home", "school", "toughbook"}
ACTIVE = {"issued", "acknowledged", "running", "adopting"}
OBSERVED = {"passed", "rejected", "failed"}
SHA = re.compile(r"^[0-9a-f]{64}$")
GIT_COMMIT = re.compile(r"^(?:[0-9a-f]{40}|[0-9a-f]{64})$")
WINDOWS_DEVICE = re.compile(r"^(?:CON|PRN|AUX|NUL|(?:COM|LPT)[1-9¹²³])$", re.IGNORECASE)
FORMAL = {"source_fingerprint_matched", "windows_ctest_all", "dev_ui_all",
          "package_ui_all", "legacy_selftest", "windows_startup",
          "owner_model_regression", "package_all_files"}

class GuardError(ValueError):
    pass

def require(condition, message):
    if not condition:
        raise GuardError(message)

def digest(value):
    data = json.dumps(value, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(data).hexdigest()

def relative(value):
    require(isinstance(value, str) and bool(value), "empty relative path")
    require(not any(char in '\\:<>"|?*' or ord(char) < 32 for char in value),
            "unsafe relative path")
    p = PurePosixPath(value)
    require(not p.is_absolute() and all(x not in ("", ".", "..") for x in value.split("/")),
            "unsafe relative path")
    for component in p.parts:
        require(component[-1] not in " ." and not WINDOWS_DEVICE.fullmatch(component.split(".",1)[0].rstrip()),
                "unsafe Windows path component")
    return p.as_posix()

def overlaps(a, b):
    a, b = relative(a).casefold(), relative(b).casefold()
    return a == b or a.startswith(b + "/") or b.startswith(a + "/")

def validate_task(t):
    require(isinstance(t.get("task_id"), str) and bool(t["task_id"]), "missing task id")
    for name in ("revision", "attempt"):
        require(type(t.get(name)) is int and t[name] > 0, "invalid " + name)
    require(t.get("owner") in ROLES, "unknown owner")
    require(t.get("kind") in {"probe", "implement", "coordination", "deploy", "cleanup"},
            "unknown task kind")
    require(t.get("state") in ACTIVE | {"queued", "reported", "accepted", "superseded",
                                       "cancel_requested", "cancelled", "offline", "blocked"},
            "unknown task state")
    relative(t.get("output_path"))
    hashes = t.get("input_hashes")
    require(isinstance(hashes, dict), "missing input hashes")
    for path, sha in hashes.items():
        relative(path)
        require(isinstance(sha, str) and SHA.fullmatch(sha), "invalid input hash")
    allowed = t.get("allowed_exe_sha256", [])
    require(isinstance(allowed,list), "invalid executable hash list")
    for sha in allowed:
        require(isinstance(sha, str) and SHA.fullmatch(sha), "invalid executable hash")
    execution = t.get("execution_kind")
    require(execution in {None, "prebuilt_executable", "source_build", "metadata_only"}, "unknown execution kind")
    if execution == "prebuilt_executable":
        require(bool(allowed), "prebuilt execution needs an authorized executable hash")
    if execution == "source_build":
        base = t.get("base_commit")
        require(isinstance(base,str) and GIT_COMMIT.fullmatch(base), "source build needs a base commit")
    scopes = t.get("write_scopes", [])
    require(isinstance(scopes, list), "invalid write scopes")
    for path in scopes:
        relative(path)
    if t["kind"] == "probe":
        require(not scopes, "probe may not write repository source")
    if t.get("integrates") or t.get("publishes"):
        require(t["owner"] == "school", "only school integrates or publishes")
    if t["kind"] == "implement" and t["owner"] != "school":
        require(t.get("isolated_branch") is True, "secondary edit needs isolated branch")
        require(t.get("branch", "").startswith("codex/" + t["owner"] + "/"),
                "secondary branch must be role-scoped")
        require(not t.get("integrates") and not t.get("publishes"),
                "secondary edit cannot integrate or publish")
    cases = t.get("expected_cases", [])
    checks = t.get("required_checks", [])
    require(isinstance(cases, list) and len(set(cases)) == len(cases),
            "duplicate or invalid expected cases")
    require(isinstance(checks, list) and len(set(checks)) == len(checks),
            "duplicate or invalid required checks")
    if t.get("publishes"):
        require(FORMAL.issubset(set(checks)), "formal release gates cannot be omitted")
    if t["kind"] == "cleanup":
        c = t.get("cleanup", {})
        for flag in ("checkpoint_reached", "references_checked", "originals_excluded",
                     "runtime_modules_checked", "resolved_paths_checked", "no_reparse_traversal"):
            require(c.get(flag) is True, "cleanup missing safety check: " + flag)
        require(c.get("review_blocked") is False, "blocked cleanup cannot be retried")
        require(c.get("in_use") is False, "in-use cleanup prohibited")
        if c.get("shared"):
            require(t["owner"] == "school", "shared cleanup executor must be school")
            require(c.get("all_references_confirmed") is True,
                    "shared cleanup has unconfirmed/offline references")
    return t

def validate_plan(plan):
    require(plan.get("schema_version") == 1, "unsupported plan schema")
    require(plan.get("coordinator") in {"home", "school"}, "invalid coordinator")
    require(plan.get("integrator") == "school" and plan.get("publisher") == "school",
            "integration and publication must have one fixed owner")
    require(plan.get("quality_floor") == "unchanged", "quality floor cannot be reduced")
    tasks = plan.get("tasks")
    require(isinstance(tasks, list), "missing tasks")
    ids = set()
    for task in tasks:
        validate_task(task)
        require(task["task_id"] not in ids, "duplicate active task id")
        ids.add(task["task_id"])
    active = [t for t in tasks if t["state"] in ACTIVE]
    for i, a in enumerate(active):
        for b in active[i+1:]:
            require(not overlaps(a["output_path"], b["output_path"]), "overlapping artifact output paths")
            require(not (a.get("publishes") and b.get("publishes")), "two publication owners")
            require(not (a.get("integrates") and b.get("integrates")), "two integration jobs")
            if a["kind"] == b["kind"] == "cleanup":
                require(not (a.get("cleanup", {}).get("shared") and b.get("cleanup", {}).get("shared")),
                        "two shared cleanup jobs")
            for x in a.get("write_scopes", []):
                for y in b.get("write_scopes", []):
                    require(not overlaps(x, y), "overlapping repository write scopes")
            if (a["owner"] == b["owner"] and a["state"] == b["state"] == "running"
                    and a.get("uses_cad_resource") and b.get("uses_cad_resource")):
                raise GuardError("two simultaneous CAD/build/timing jobs on one machine")
    return plan

def task_for(plan, task_id):
    validate_plan(plan)
    found = [t for t in plan["tasks"] if t["task_id"] == task_id]
    require(len(found) == 1, "unknown task")
    require(found[0]["state"] in ACTIVE, "task is not currently authorized")
    return found[0]

def validate_ack(task, ack):
    for name in ("task_id", "revision", "attempt", "owner", "output_path"):
        require(ack.get(name) == task[name], "ack mismatch: " + name)
    require(ack.get("assignment_sha256") == digest(task), "ack refers to a different assignment")
    require(ack.get("input_hashes") == task["input_hashes"], "ack input hash mismatch")
    require(bool(ack.get("actual_hostname")), "ack lacks actual machine name")
    expected = task.get("expected_hostname")
    if expected:
        require(ack["actual_hostname"].casefold() == expected.casefold(), "wrong physical machine")
    allowed = task.get("allowed_exe_sha256", [])
    if allowed:
        require(ack.get("exe_sha256") in allowed, "ack executable not authorized")

def validate_report(plan, ack, report):
    t = task_for(plan, report.get("task_id"))
    validate_ack(t, ack)
    for name in ("task_id", "revision", "attempt", "owner", "output_path"):
        require(report.get(name) == t[name], "stale or mismatched report: " + name)
    require(report.get("assignment_sha256") == digest(t), "report assignment hash mismatch")
    require(report.get("input_hashes") == t["input_hashes"], "report input mismatch")
    require(report.get("source_inputs_unchanged") is True, "original input preservation not proved")
    require(report.get("actual_hostname") == ack["actual_hostname"], "report machine changed")
    if t.get("allowed_exe_sha256"):
        require(report.get("exe_sha256") == ack.get("exe_sha256"), "report executable changed")
    for path in report.get("changed_source_paths", []):
        p = relative(path)
        require(any(p == x or p.startswith(x + "/") for x in t.get("write_scopes", [])),
                "source change outside assigned scope")
    results = report.get("case_results")
    require(isinstance(results, dict), "missing case results")
    require(set(results) == set(t.get("expected_cases", [])), "case coverage missing or unexpected")
    require(all(v in OBSERVED for v in results.values()), "unexecuted case cannot be completed")
    checks = report.get("checks", {})
    require(all(checks.get(c) == "passed" for c in t.get("required_checks", [])),
            "required check missing or failed")
    if t["kind"] != "probe":
        require(all(v == "passed" for v in results.values()), "failed case cannot complete a fix")
    if t.get("publishes"):
        require(report.get("source_clean") is True, "release source must be fixed and clean")
        require(report.get("formal_evidence_verified") is True, "release lacks formal evidence")
    evidence = report.get("evidence_hashes", {})
    require(isinstance(evidence, dict) and bool(evidence), "missing evidence manifest")
    for name, sha in evidence.items():
        relative(name)
        require(isinstance(sha, str) and SHA.fullmatch(sha), "invalid evidence hash")
    return {"status": "accepted_observation" if t["kind"] == "probe" else "accepted_report",
            "software_fixed": False,
            "evidence_bytes_verified": False,
            "publication_executed": False,
            "findings_present": any(v != "passed" for v in results.values())}

def verify_files(root, files):
    root = Path(root).resolve()
    for name, expected in files.items():
        p = root
        for component in PurePosixPath(relative(name)).parts:
            p /= component
            attributes = p.lstat()
            junction_tag = getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", -1)
            require(not stat.S_ISLNK(attributes.st_mode)
                    and getattr(attributes, "st_reparse_tag", None) != junction_tag,
                    "file path crosses a symbolic link or junction")
        require(stat.S_ISREG(attributes.st_mode) and p.resolve(strict=True).is_relative_to(root),
                "file escaped input root or is not a regular file")
        with p.open("rb") as source:
            require(hashlib.file_digest(source,"sha256").hexdigest() == expected, "file hash mismatch: " + name)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="command", required=True)
    a = sub.add_parser("check-plan"); a.add_argument("plan")
    a = sub.add_parser("check-report")
    for name in ("plan", "ack", "report"): a.add_argument(name)
    a.add_argument("--evidence-root", required=True)
    a = sub.add_parser("check-inputs"); a.add_argument("task"); a.add_argument("input_root")
    a.add_argument("--exe")
    args = p.parse_args()
    read = lambda path: json.loads(Path(path).read_text(encoding="utf-8-sig"))
    try:
        if args.command == "check-plan":
            plan = validate_plan(read(args.plan)); result = {"status": "plan_valid", "tasks": len(plan["tasks"])}
        elif args.command == "check-inputs":
            t = validate_task(read(args.task)); verify_files(args.input_root, t["input_hashes"])
            actual_exe = None
            if t.get("allowed_exe_sha256"):
                require(bool(args.exe), "executable path is required")
                actual_exe = hashlib.sha256(Path(args.exe).read_bytes()).hexdigest()
                require(actual_exe in t["allowed_exe_sha256"], "executable bytes not authorized")
            result = {"status": "input_hashes_verified", "task_id": t["task_id"],
                      "exe_sha256": actual_exe}
        else:
            report = read(args.report)
            result = validate_report(read(args.plan), read(args.ack), report)
            verify_files(args.evidence_root, report["evidence_hashes"])
            result["evidence_bytes_verified"] = True
        print(json.dumps(result, ensure_ascii=False))
    except (GuardError, OSError, ValueError, KeyError, TypeError) as e:
        print(json.dumps({"status": "rejected", "reason": str(e)}, ensure_ascii=False))
        return 2
    return 0

if __name__ == "__main__":
    sys.exit(main())
