import os
import unittest
from unittest.mock import patch

import retry


def job(name, number=1):
    return {"id": number, "check_run_url": f"checks/{number}", "conclusion": "failure",
            "steps": [{"name": name, "conclusion": "failure",
                       "started_at": "2027-01-01T07:02:30Z", "completed_at": "2027-01-01T07:07:30Z"}]}


class RetryTests(unittest.TestCase):
    def setUp(self):
        self.run_info = dict(id=123, path=".github/workflows/ci.yml", workflow_id=42,
                             status="completed", conclusion="failure", event="pull_request",
                             head_repository={"id": 11, "owner": {"login": "owner"}}, head_sha="abc",
                             head_branch="feature/test", run_attempt=1)
        self.runs = [self.run_info]
        self.jobs = [job("Install Qt 6.12.1 (linux_gcc_64)")]
        self.messages = {1: "The operation was canceled."}
        self.pr_sha = "abc"
        self.posts = []

    def fake_api(self, path, method="GET"):
        if method == "POST":
            self.posts.append(path)
        elif path == "actions/runs/123":
            return self.run_info
        elif path.endswith("/jobs?per_page=100"):
            return {"jobs": self.jobs, "total_count": len(self.jobs)}
        elif path.startswith("check-runs/"):
            msg = self.messages.get(int(path.split("/")[1]), "")
            return [{"message": msg, "annotation_level": "failure"}]
        elif path.startswith("actions/workflows/42/runs?"):
            return {"workflow_runs": self.runs}
        elif path.startswith("pulls?"):
            return [{"number": 130, "head": {"sha": self.pr_sha}}]
        else:
            self.fail(path)

    def evaluate(self, expected=None):
        with patch.dict(os.environ, RUN_ID="123", EXPECTED_ATTEMPT="1"), patch.object(retry, "api", self.fake_api):
            retry.main()
        self.assertEqual(self.posts, [expected] if expected else [])

    def test_qt_timeout_with_downstream_gate(self):
        self.jobs.append(job("Verify Linux build and test shards passed", 2))
        self.evaluate("actions/jobs/1/rerun")

    def test_runner_capacity(self):
        self.jobs[0].update(steps=[], conclusion="cancelled")
        self.run_info["conclusion"] = "cancelled"
        self.messages[1] = "The job was not acquired by Runner of type hosted even after multiple attempts"
        self.evaluate("actions/jobs/1/rerun")

    def test_manual_cancellation(self):
        self.messages[1] = "The run was canceled by @someone.\nThe operation was canceled."
        self.evaluate()

    def test_ambiguous_cancellation(self):
        self.run_info["conclusion"] = "cancelled"
        self.evaluate()

    def test_mixed_real_failure(self):
        for name in ("Run Qt regression shard (parallel)", "Build app", "Measure this build against the budget",
                     "Run Rust quality gates", "Unknown"):
            self.jobs[1:] = [job(name, 2)]
            self.messages[2] = "ETIMEDOUT"
            self.evaluate()

    def test_multiple_network_failures(self):
        self.jobs.append(job("Download prebuilt test binaries", 2))
        self.messages[2] = "HTTP 503"
        self.evaluate("actions/runs/123/rerun-failed-jobs")

    def test_deterministic_install_failure(self):
        self.messages[1] = "Module not found"
        self.evaluate()

    def test_replaced_run(self):
        self.runs.insert(0, dict(self.run_info, id=456))
        self.evaluate()

    def test_same_branch_from_another_fork(self):
        self.runs.insert(0, dict(self.run_info, id=456, head_repository={"id": 22}))
        self.evaluate("actions/jobs/1/rerun")

    def test_different_pr_from_same_source(self):
        self.run_info["pull_requests"] = [{"number": 130}]
        self.runs.insert(0, dict(self.run_info, id=456, pull_requests=[{"number": 131}]))
        self.evaluate("actions/jobs/1/rerun")

    def test_closed_pr_with_another_open_on_same_branch(self):
        self.run_info["pull_requests"] = [{"number": 131}]
        self.evaluate()

    def test_changed_head(self):
        self.pr_sha = "def"
        self.evaluate()

    def test_eligibility(self):
        self.assertFalse(retry.eligible(dict(self.run_info, run_attempt=3), ""))
        self.assertFalse(retry.eligible(dict(self.run_info, path=".github/workflows/release.yml"), ""))
        self.assertFalse(retry.eligible(self.run_info, "2"))
        self.assertTrue(retry.eligible(dict(self.run_info, run_attempt=2), "2"))
