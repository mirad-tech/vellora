"""Retry only confirmed infrastructure failures. No PR code, logs or artifacts."""
import datetime
import json
import os
import re
import subprocess
from urllib.parse import urlencode


WORKFLOWS = {".github/workflows/ci.yml", ".github/workflows/cache-warmup.yml"}
GATES = {
    "Verify Linux build and test shards passed",
    "Verify macOS build and test shards passed",
    "Verify Windows build and test shards passed",
    "Both platforms within budget",
}
RUNNER_ERROR = re.compile(
    r"job was not acquired by Runner|hosted runner.*lost communication|"
    r"runner has lost communication with the server", re.I)
NETWORK_ERROR = re.compile(
    r"ETIMEDOUT|ECONNRESET|EAI_AGAIN|connection (?:reset|timed out)|"
    r"temporary failure in name resolution|(?:HTTP|status code)[: ]+(?:429|502|503|504)\b|"
    r"timed out after|exceeded the maximum execution time", re.I)


def classify(job, messages, cancelled=False):
    if re.search(r"(?:cancelled|canceled) by ", messages, re.I):
        return "stop"
    failed = [s for s in job["steps"] if s["conclusion"] in ("failure", "timed_out", "cancelled")]
    if not failed:
        return "retry" if RUNNER_ERROR.search(messages) else "stop"
    step = failed[0]
    name = step["name"]
    if name in GATES and len(failed) == 1:
        return "gate"
    if step["conclusion"] == "cancelled" and RUNNER_ERROR.search(messages):
        return "retry"
    if not name.startswith(("Install Qt ", "Install system packages", "Download ",
                            "Cache ", "Restore ", "Install Rust toolchain", "Checkout repository")):
        return "stop"
    if NETWORK_ERROR.search(messages) or step["conclusion"] == "timed_out":
        return "retry"
    # GitHub can report a step timeout as a failure, with only a cancellation
    # message. Require the configured timeout and exclude cancelled workflows.
    limit = 300 if name.startswith(("Install Qt ", "Install system packages")) else 180
    if step["started_at"] and step["completed_at"] and job["conclusion"] == "failure":
        start, end = (datetime.datetime.fromisoformat(step[k]) for k in ("started_at", "completed_at"))
        if (not cancelled and limit - 2 <= (end - start).total_seconds() <= limit + 30
                and "operation was canceled" in messages.lower()):
            return "retry"
    return "stop"


def api(path, method="GET"):
    data = subprocess.check_output(["gh", "api", "--method", method,
                                    f"repos/{os.environ['GITHUB_REPOSITORY']}/{path}"])
    return json.loads(data) if data.strip() else None


def eligible(run, expected):
    return (run["status"] == "completed" and run["conclusion"] in ("failure", "timed_out", "cancelled")
            and run["path"] in WORKFLOWS and run["run_attempt"] < 3
            and (not expected or run["run_attempt"] == int(expected)))


def latest_for_source(run):
    # The branch filter alone also returns identically named branches on forks.
    repo_id = run["head_repository"]["id"]
    numbers = {pr["number"] for pr in run.get("pull_requests", [])}
    for page in range(1, 11):  # GitHub caps filtered workflow searches at 1,000.
        query = urlencode({"branch": run["head_branch"], "event": run["event"],
                           "per_page": 100, "page": page})
        runs = api(f"actions/workflows/{run['workflow_id']}/runs?{query}")["workflow_runs"]
        for candidate in runs:
            if (candidate.get("head_repository") or {}).get("id") != repo_id:
                continue
            # GitHub may omit PR associations for forks or closed PRs.
            other = {pr["number"] for pr in candidate.get("pull_requests", [])}
            if numbers and other and numbers.isdisjoint(other):
                continue
            return candidate
        if len(runs) < 100:
            break
    return None


def main():
    run_id = int(os.environ["RUN_ID"])
    path = f"actions/runs/{run_id}"
    run = api(path)
    if not eligible(run, os.environ.get("EXPECTED_ATTEMPT")):
        return "Ineligible workflow, stale event or attempt limit reached"
    attempt = run["run_attempt"]
    jobs = api(f"{path}/attempts/{attempt}/jobs?per_page=100")
    if len(jobs["jobs"]) != jobs["total_count"]:
        return "Incomplete job list"
    retry = []
    for job in jobs["jobs"]:
        if job["conclusion"] in ("success", "skipped"):
            continue
        check = int(job["check_run_url"].split("/")[-1])
        annotations = api(f"check-runs/{check}/annotations?per_page=100")
        messages = "\n".join(a["message"] for a in annotations if a["annotation_level"] == "failure")
        decision = classify(job, messages, run["conclusion"] == "cancelled")
        print(f"Job {job['id']}: {decision}")
        if decision == "stop":
            return "Ambiguous cancellation or non-infrastructure failure"
        if decision == "retry":
            retry.append(job["id"])
    if not retry:
        return "No infrastructure failure"
    # Compare IDs as well as SHAs: a newer run can target the same commit.
    repo = run["head_repository"]
    if not repo:
        return "Source repository removed"
    latest = latest_for_source(run)
    if not latest or latest["id"] != run_id or not eligible(latest, attempt):
        return "Superseded or already retried"
    if run["event"] == "pull_request":
        head = f"{repo['owner']['login']}:{run['head_branch']}"
        prs = api("pulls?" + urlencode({"state": "open", "head": head}))
        numbers = {pr["number"] for pr in run.get("pull_requests", [])}
        if not any(pr["head"]["sha"] == run["head_sha"] and (not numbers or pr["number"] in numbers)
                   for pr in prs):
            return "PR closed or head changed"
    target = f"actions/jobs/{retry[0]}/rerun" if len(retry) == 1 else f"{path}/rerun-failed-jobs"
    api(target, "POST")
    return f"Requested attempt {attempt + 1} for run {run_id}, infrastructure jobs: {retry}"


if __name__ == "__main__":
    print(main())
