import copy
import hashlib
import tempfile
import unittest
from pathlib import Path
import coordination_guard as g

A, B = "a" * 64, "b" * 64

def task():
    return {"task_id":"EXAMPLE-PROBE", "revision":1, "attempt":1, "owner":"toughbook",
            "kind":"probe", "state":"running", "output_path":"results/TB/r1/a1", "expected_hostname":"EXAMPLE-WORKER",
            "input_hashes":{"model.kcd2":A}, "allowed_exe_sha256":[B],
            "write_scopes":[], "expected_cases":["roof","window","wall"],
            "required_checks":["source_preserved"], "uses_cad_resource":True}

def plan(t=None):
    return {"schema_version":1,"coordinator":"home","integrator":"school",
            "publisher":"school","quality_floor":"unchanged","tasks":[t or task()]}

def ack(t):
    return {k:t[k] for k in ("task_id","revision","attempt","owner","output_path")} | {
        "assignment_sha256":g.digest(t),"input_hashes":t["input_hashes"],
        "actual_hostname":"EXAMPLE-WORKER","exe_sha256":B}

def report(t):
    return ack(t) | {"source_inputs_unchanged":True,
        "changed_source_paths":[], "case_results":{"roof":"passed","window":"rejected","wall":"failed"},
        "checks":{"source_preserved":"passed"},"evidence_hashes":{"result.json":A}}

class ProtocolTests(unittest.TestCase):
    def rejects(self, fn, *args):
        with self.assertRaises(g.GuardError): fn(*args)

    def test_good_probe_accepts_failure_evidence_but_never_claims_fix(self):
        t=task(); r=g.validate_report(plan(t),ack(t),report(t))
        self.assertEqual(r["status"],"accepted_observation")
        self.assertTrue(r["findings_present"])
        self.assertFalse(r["software_fixed"])
        self.assertFalse(r["publication_executed"])
        self.assertFalse(r["evidence_bytes_verified"])

    def test_wrong_input_hash(self):
        t=task(); a=ack(t); a["input_hashes"]={"model.kcd2":B}
        self.rejects(g.validate_report,plan(t),a,report(t))

    def test_wrong_executable(self):
        t=task(); a=ack(t); a["exe_sha256"]=A
        self.rejects(g.validate_report,plan(t),a,report(t))

    def test_execution_kind_requires_matching_provenance(self):
        t=task() | {"execution_kind":"prebuilt_executable"}
        g.validate_task(t)
        self.rejects(g.validate_task,t | {"allowed_exe_sha256":[]})
        source=t | {"execution_kind":"source_build"}
        self.rejects(g.validate_task,source)
        g.validate_task(source | {"base_commit":"c"*40})
        g.validate_task(task() | {"kind":"coordination","owner":"home","execution_kind":"metadata_only"})

    def test_wrong_physical_machine(self):
        t=task(); a=ack(t); a["actual_hostname"]="other-PC"
        self.rejects(g.validate_report,plan(t),a,report(t))

    def test_late_report_from_old_revision(self):
        old=task(); newer=copy.deepcopy(old); newer["revision"]=2
        self.rejects(g.validate_report,plan(newer),ack(old),report(old))

    def test_late_report_from_old_attempt(self):
        old=task(); newer=copy.deepcopy(old); newer["attempt"]=2
        self.rejects(g.validate_report,plan(newer),ack(old),report(old))

    def test_no_ack_or_changed_assignment(self):
        t=task(); a=ack(t); a["assignment_sha256"]=B
        self.rejects(g.validate_report,plan(t),a,report(t))

    def test_missing_unrun_or_extra_test_cannot_complete(self):
        for change in ("missing","not_run","extra"):
            t=task(); r=report(t)
            if change=="missing": del r["case_results"]["wall"]
            if change=="not_run": r["case_results"]["wall"]="not_run"
            if change=="extra": r["case_results"]["unassigned"]="passed"
            self.rejects(g.validate_report,plan(t),ack(t),r)

    def test_overlap_or_child_scope_is_rejected(self):
        a=task() | {"task_id":"A","owner":"school","kind":"implement","write_scopes":["src"]}
        b=copy.deepcopy(a) | {"task_id":"B","output_path":"results/second","write_scopes":["src/apps"]}
        self.rejects(g.validate_plan,plan(a) | {"tasks":[a,b]})

    def test_simultaneous_cad_jobs_on_same_pc(self):
        a=task(); b=copy.deepcopy(a) | {"task_id":"second","output_path":"results/second"}
        self.rejects(g.validate_plan,plan(a) | {"tasks":[a,b]})

    def test_secondary_cannot_integrate_or_publish_or_write_in_probe(self):
        for change in ({"integrates":True},{"publishes":True},{"write_scopes":["src"]}):
            self.rejects(g.validate_task,task() | change)

    def test_isolated_secondary_change_has_no_shared_integration(self):
        t=task() | {"kind":"implement","isolated_branch":True,
                    "branch":"codex/toughbook/independent","write_scopes":["docs/isolated"]}
        self.assertEqual(g.validate_task(t)["kind"],"implement")
        self.rejects(g.validate_task,t | {"branch":"codex/school/selection-routes"})
        self.rejects(g.validate_task,t | {"integrates":True})

    def test_source_changes_outside_scope(self):
        t=task(); r=report(t); r["changed_source_paths"]=["src/kernel.cpp"]
        self.rejects(g.validate_report,plan(t),ack(t),r)

    def test_revoked_task_cannot_submit(self):
        t=task(); old_ack=ack(t); r=report(t); t["state"]="superseded"
        self.rejects(g.validate_report,plan(t),old_ack,r)

    def test_path_escape_variants(self):
        for path in ("../secret","/absolute","C:/data","a/../b","a\\b","a//b","a/./b"):
            self.rejects(g.relative,path)

    def test_windows_file_aliases_are_rejected(self):
        for path in ("plans /jobs","plans./jobs","NUL.json","data/COM2","data/file?.json"):
            self.rejects(g.relative,path)

    def test_paths_conflict_under_windows_casing(self):
        a=task()
        b=copy.deepcopy(a) | {"task_id":"other","owner":"school","output_path":"Results/tb/R1/a1/control"}
        self.rejects(g.validate_plan,plan(a) | {"tasks":[a,b]})

    def test_quality_reduction_or_missing_release_gates(self):
        self.rejects(g.validate_plan,plan() | {"quality_floor":"reduced"})
        t=task() | {"owner":"school","kind":"implement","publishes":True}
        self.rejects(g.validate_task,t)

    def test_failed_fix_cannot_complete(self):
        t=task() | {"owner":"school","kind":"implement","expected_hostname":None}
        self.rejects(g.validate_report,plan(t),ack(t),report(t))

    def test_missing_or_failed_required_check(self):
        t=task()
        for checks in ({},{"source_preserved":"failed"}):
            self.rejects(g.validate_report,plan(t),ack(t),report(t) | {"checks":checks})

    def test_dangerous_or_blocked_cleanup_is_rejected(self):
        c={"checkpoint_reached":True,"references_checked":True,"originals_excluded":True,
           "runtime_modules_checked":True,"resolved_paths_checked":True,"no_reparse_traversal":True,
           "review_blocked":False,"in_use":False,"shared":True,"all_references_confirmed":True}
        t=task() | {"owner":"school","kind":"cleanup","cleanup":c}
        g.validate_task(t)
        for key,value in (("runtime_modules_checked",False),("review_blocked",True),
                          ("in_use",True),("all_references_confirmed",False)):
            self.rejects(g.validate_task,t | {"cleanup":c | {key:value}})
        self.rejects(g.validate_task,t | {"owner":"toughbook"})

    def test_duplicate_release_or_integration_is_rejected(self):
        a=task() | {"task_id":"first", "owner":"school", "kind":"implement",
                    "integrates":True, "uses_cad_resource":False}
        b=copy.deepcopy(a) | {"task_id":"second","output_path":"results/second"}
        self.rejects(g.validate_plan,plan(a) | {"tasks":[a,b]})

    def test_actual_file_bytes_must_match(self):
        expected=hashlib.sha256(b"proof").hexdigest()
        with tempfile.TemporaryDirectory() as folder:
            path=Path(folder)/"proof.json"
            path.write_bytes(b"proof")
            g.verify_files(folder,{"proof.json":expected})
            path.write_bytes(b"altered")
            self.rejects(g.verify_files,folder,{"proof.json":expected})

    def test_output_path_is_required_and_bounded(self):
        t=task(); del t["output_path"]
        self.rejects(g.validate_task,t)
        self.rejects(g.validate_task,task() | {"output_path":"../source"})

    def test_output_path_collision_or_mismatch_is_rejected(self):
        a=task(); b=copy.deepcopy(a) | {"task_id":"second","owner":"school"}
        self.rejects(g.validate_plan,plan(a) | {"tasks":[a,b]})
        r=report(a); r["output_path"]="results/wrong"
        self.rejects(g.validate_report,plan(a),ack(a),r)

    def test_evidence_manifest_is_mandatory(self):
        t=task(); r=report(t); r["evidence_hashes"]={}
        self.rejects(g.validate_report,plan(t),ack(t),r)

if __name__=="__main__":
    unittest.main(verbosity=2)
