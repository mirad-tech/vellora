#!/usr/bin/env python3
"""Static check that Qt regression suite lists stay in sync across build scripts and CI.

Checks:
1. qt-app/build.ps1 and qt-app/build.sh list the exact same suites, with no
   duplicates, matching qt-app/tests/*.pro (excluding shared test_lib_*.pro).
2. .github/workflows/ci.yml Windows build-windows / test-windows select the same
   suites on pull_request, and build + run every suite on workflow_dispatch
   (modeling GitHub Actions truthiness for `A && B || C`, where '' is falsy).
3. Linux and macOS each build all suites and run the shared shards exactly once.

Run from anywhere; reads files only. Exit status 1 lists every problem.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def duplicates(items: list[str]) -> list[str]:
  seen: set[str] = set()
  dups: list[str] = []
  for item in items:
    if item in seen and item not in dups:
      dups.append(item)
    seen.add(item)
  return dups


def section(yml: str, start_job: str) -> str:
  marker = f"\n  {start_job}:\n"
  if marker not in yml:
    raise ValueError(f"ci.yml: job {start_job!r} not found")
  body = yml.split(marker, 1)[1]
  next_job = re.search(r"\n  [a-z][a-z0-9-]*:\n", body)
  return body[: next_job.start()] if next_job else body


def parse_build_ps1(text: str) -> list[str]:
  if "$suites = $allSuites" not in text:
    raise ValueError("qt-app/build.ps1: fallback `$suites = $allSuites` not found")
  match = re.search(r"\$allSuites\s*=\s*@\((.*?)\n\)", text, re.S)
  if not match:
    raise ValueError("qt-app/build.ps1: `$allSuites = @(...)` block not found")
  suites = re.findall(r"@\{\s*Project\s*=\s*'(\w+)';\s*Output\s*=", match.group(1))
  if not suites:
    raise ValueError("qt-app/build.ps1: no suite entries found in `$allSuites`")
  return suites


def parse_build_sh(text: str) -> list[str]:
  match = re.search(r"^\s*suites=\((.*?)\n\s*\)", text, re.M | re.S)
  if not match:
    raise ValueError("qt-app/build.sh: `suites=(...)` block not found")
  suites = re.findall(r'^\s*"(\w+):[\w-]+:vellora-[\w-]+"', match.group(1), re.M)
  if not suites:
    raise ValueError("qt-app/build.sh: no suite entries found in `suites`")
  return suites


def check_texts(
    ci_yml: str,
    build_ps1: str,
    build_sh: str,
    test_pros: list[str] | None = None,
) -> list[str]:
  ci_yml = ci_yml.replace("\r\n", "\n")
  build_ps1 = build_ps1.replace("\r\n", "\n")
  build_sh = build_sh.replace("\r\n", "\n")
  problems: list[str] = []

  try:
    ps_suites = parse_build_ps1(build_ps1)
    sh_suites = parse_build_sh(build_sh)
  except ValueError as exc:
    return [str(exc)]

  for label, items in [("qt-app/build.ps1", ps_suites), ("qt-app/build.sh", sh_suites)]:
    dups = duplicates(items)
    if dups:
      problems.append(f"{label}: duplicate suites: {', '.join(dups)}")

  ps_set, sh_set = set(ps_suites), set(sh_suites)
  if ps_set != sh_set:
    only_ps = sorted(ps_set - sh_set)
    only_sh = sorted(sh_set - ps_set)
    if only_ps:
      problems.append(f"qt-app/build.sh missing suites from build.ps1: {', '.join(only_ps)}")
    if only_sh:
      problems.append(f"qt-app/build.ps1 missing suites from build.sh: {', '.join(only_sh)}")

  if test_pros is not None:
    pro_set = set(test_pros)
    unregistered = sorted(pro_set - ps_set)
    missing_pro = sorted(ps_set - pro_set)
    if unregistered:
      problems.append(f"qt-app/tests/*.pro not listed in build.ps1: {', '.join(unregistered)}")
    if missing_pro:
      problems.append(f"qt-app/build.ps1 suites missing qt-app/tests/<name>.pro: {', '.join(missing_pro)}")

  try:
    build_win = section(ci_yml, "build-windows")
    test_win = section(ci_yml, "test-windows")
  except ValueError as exc:
    problems.append(str(exc))
    return problems

  exprs = re.findall(
      r"VELLORA_QT_SUITES:\s*\$\{\{\s*github\.event_name\s*==\s*'(\w+)'\s*&&\s*'([^']*)'\s*\|\|\s*'([^']*)'\s*\}\}",
      build_win,
  )
  if len(exprs) != 1:
    problems.append(f"ci.yml build-windows: expected 1 VELLORA_QT_SUITES expression, found {len(exprs)}")
  else:
    event_name, yes_val, no_val = exprs[0]
    win_run_envs = re.findall(r"^\s*VELLORA_QT_SUITES:\s*(.+?)\s*$", test_win, re.M)
    if win_run_envs != ["${{ github.event_name == 'workflow_dispatch' && matrix.full_suites || matrix.pr_suites }}"]:
      problems.append(f"ci.yml test-windows: unexpected VELLORA_QT_SUITES env: {win_run_envs!r}")
    if "./qt-app/build.ps1 -Test -RunOnly" not in test_win:
      problems.append("ci.yml test-windows: expected `./qt-app/build.ps1 -Test -RunOnly`")

    for trigger, key in [("pull_request", "pr_suites"), ("workflow_dispatch", "full_suites")]:
      # In GitHub Actions expressions, `cond && '' || fallback` evaluates to
      # `fallback` because an empty string is falsy.
      selected = yes_val if (trigger == event_name and yes_val) else no_val
      built_list = selected.split() if selected.strip() else list(ps_suites)
      built_dups = duplicates(built_list)
      if built_dups:
        problems.append(f"ci.yml build-windows ({trigger}): duplicate built suites: {', '.join(built_dups)}")
      built_set = set(built_list)

      requested_list = " ".join(re.findall(rf"^\s+{key}:\s*'([^']+)'", test_win, re.M)).split()
      if not requested_list:
        problems.append(f"ci.yml test-windows ({trigger}): no `{key}` shard entries found")
        continue
      req_dups = duplicates(requested_list)
      if req_dups:
        problems.append(f"ci.yml test-windows ({trigger}): duplicate suites across shards: {', '.join(req_dups)}")
      req_set = set(requested_list)

      unknown_built = sorted(built_set - ps_set)
      unknown_req = sorted(req_set - ps_set)
      if unknown_built:
        problems.append(f"ci.yml build-windows ({trigger}): unknown suites: {', '.join(unknown_built)}")
      if unknown_req:
        problems.append(f"ci.yml test-windows ({trigger}): unknown suites: {', '.join(unknown_req)}")

      expected = ps_set if trigger == "workflow_dispatch" else req_set
      missing_built = sorted(expected - built_set)
      extra_built = sorted(built_set - expected)
      missing_req = sorted(expected - req_set)
      if missing_built:
        problems.append(f"ci.yml build-windows ({trigger}): not built: {', '.join(missing_built)}")
      if extra_built:
        problems.append(f"ci.yml build-windows ({trigger}): built but not run: {', '.join(extra_built)}")
      if missing_req:
        problems.append(f"ci.yml test-windows ({trigger}): missing from `{key}` shards: {', '.join(missing_req)}")

  try:
    # Follow only the three aliases used by these jobs; keep the check
    # dependency-free on fresh Windows installations.
    shared = section(ci_yml, "test-linux")
    shards = re.findall(r"- shard: (\w+)\n +suites: '([^']+)'", shared)
    if [name for name, _ in shards] != ["serial", "parallel"] or "include: &qt-shards" not in shared:
      problems.append("ci.yml: expected serial and parallel entries in &qt-shards")
    requested = [suite for _, names in shards for suite in names.split()]
    if sorted(requested) != sorted(sh_suites):
      problems.append(f"ci.yml: Qt shard mismatch: duplicates={duplicates(requested)}, "
                      f"missing={sorted(sh_set-set(requested))}, unknown={sorted(set(requested)-sh_set)}")
    for platform, arch in [("linux", "x86_64"), ("linux-arm", "aarch64"), ("macos", None)]:
      build = section(ci_yml, "build-" + platform)
      test = section(ci_yml, "test-" + platform)
      if arch and (f"arch: {arch}\n" not in build or f"arch: [{arch}]" not in test):
        problems.append(f"ci.yml: missing build/test architecture {arch}")
      if "shard: [serial, parallel]" not in test or (platform != "linux" and "include: *qt-shards" not in test):
        problems.append(f"ci.yml: test-{platform} must use both shared shards")
      if platform == "linux-arm":
        if "steps: *linux-build" not in build or "steps: *linux-tests" not in test:
          problems.append("ci.yml: ARM must reuse Linux build and test steps")
        continue
      if "./qt-app/build.sh --test --build-only" not in build or "VELLORA_QT_SUITES:" in build:
        problems.append(f"ci.yml: build-{platform} must build all suites")
      if ("./qt-app/build.sh --test --run-only" not in test or
          re.findall(r"^\s*VELLORA_QT_SUITES:\s*(.+)$", test, re.M) != ["${{ matrix.suites }}"]):
        problems.append(f"ci.yml: test-{platform} must run only matrix.suites")
  except ValueError as exc:
    problems.append(str(exc))

  return problems


def check_repo(root: Path = ROOT) -> list[str]:
  test_pros = sorted(
      p.stem for p in (root / "qt-app" / "tests").glob("*.pro") if not p.stem.startswith("test_lib_")
  )
  return check_texts(
      (root / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8"),
      (root / "qt-app" / "build.ps1").read_text(encoding="utf-8"),
      (root / "qt-app" / "build.sh").read_text(encoding="utf-8"),
      test_pros=test_pros,
  )


def main() -> int:
  problems = check_repo(ROOT)
  if problems:
    for problem in problems:
      print(problem, file=sys.stderr)
    return 1
  count = len(parse_build_ps1((ROOT / "qt-app" / "build.ps1").read_text(encoding="utf-8")))
  print(f"OK: {count} Qt regression suites match across qt-app/tests, build.ps1, build.sh and ci.yml.")
  return 0


if __name__ == "__main__":
  sys.exit(main())
