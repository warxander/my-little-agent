import argparse
import asyncio
import json
import os
import re
import subprocess
import sys
import tempfile
from datetime import datetime
from pathlib import Path

from relay import relay

HERE = Path(__file__).resolve().parent
BUILD = HERE.parents[1] / "build/harbor"
DATASET = "terminal-bench/terminal-bench-2-1@6"
DOWNLOAD_CONCURRENCY = 4
DOWNLOAD_ATTEMPTS = 3
AGENT_SETTINGS = (
    "model", "contextSize", "maxTurns", "bashTimeout", "reserveTokens",
    "temperature", "topP", "topK", "minP", "seed", "repetitionPenalty",
    "presencePenalty", "frequencyPenalty", "maxOutputTokens", "reasoning",
    "thinking", "thinkingBudget",
)
DATASET_SIZE = 89
SMOKE_ONLY = (
    "break-filter-js-from-html",
    "crack-7z-hash",
    "dna-assembly",
    "dna-insert",
    "feal-differential-cryptanalysis",
    "feal-linear-cryptanalysis",
    "protein-assembly",
    "vulnerable-secret",
)


def parse_args():
    parser = argparse.ArgumentParser()
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument(
        "--task", default="fix-git", metavar="NAME", help="Run one task by name (default: fix-git)"
    )
    selection.add_argument(
        "--all", dest="task", action="store_const", const=None, help="Run all tasks available in this mode"
    )
    parser.add_argument("--concurrency", type=int, default=1, metavar="N", help="Concurrent trials (default: 1)")
    parser.add_argument("--smoke", action="store_true", help="Test the integration without a model")
    parser.add_argument("--config", type=Path, default=Path.home() / ".my-little-agent/settings.json")
    args = parser.parse_args()
    if args.concurrency < 1:
        parser.error("--concurrency must be a positive integer")
    if args.task is not None:
        args.task = args.task.removeprefix("terminal-bench/")
        if not re.fullmatch(r"[a-z0-9][a-z0-9.-]*", args.task):
            parser.error("--task expects a single task name without wildcards")
        if not args.smoke and args.task in SMOKE_ONLY:
            parser.error(f"{args.task} is only available in smoke mode")
    return args


async def prepare_tasks(selected_task, smoke):
    from harbor.api.client import api_client_scope
    from harbor.registry.client.package import PackageDatasetClient
    from harbor.tasks.client import TaskClient
    from harbor_client import StorageTransferError

    async with api_client_scope():
        dataset = await PackageDatasetClient().get_dataset_metadata(DATASET)
        tasks = [
            task for task in dataset.task_ids
            if (selected_task is None or task.name == selected_task)
            and (smoke or task.name not in SMOKE_ONLY)
        ]
        if not tasks:
            sys.exit(f"Unknown task in {DATASET}: {selected_task}")
        missing = [task for task in tasks if not task.get_local_path().is_dir()]
        if not missing:
            return

        print(f"Downloading {len(missing)} of {len(tasks)} task packages.", flush=True)
        client = TaskClient()
        limit = asyncio.Semaphore(DOWNLOAD_CONCURRENCY)

        async def download(task):
            for attempt in range(1, DOWNLOAD_ATTEMPTS + 1):
                try:
                    async with limit:
                        await client.download_tasks(
                            [task], dataset_versions={task: dataset.dataset_version_id}
                        )
                    return
                except* StorageTransferError as errors:
                    error = errors.exceptions[0]
                    cause = error.__context__
                    status = error.status_code
                    detail = f"HTTP {status}" if status else str(error)
                    if cause:
                        detail = type(cause).__name__
                    permanent = status and status < 500 and status not in (408, 429)
                    if permanent or attempt == DOWNLOAD_ATTEMPTS or isinstance(cause, OSError):
                        raise RuntimeError(f"Cannot download {task.name} ({detail})") from None
                    delay = 2 ** attempt
                    print(f"Download of {task.name} failed ({detail}). Retrying in {delay}s.", flush=True)
                    await asyncio.sleep(delay)

        await asyncio.gather(*(download(task) for task in missing))


def check_results(job, selected_task, smoke):
    if selected_task is None:
        trials = json.loads((job / "lock.json").read_text())["trials"]
        remaining = {trial["task"]["name"].split("/")[-1] for trial in trials}
        expected = DATASET_SIZE if smoke else DATASET_SIZE - len(SMOKE_ONLY)
        if len(trials) != expected or len(remaining) != expected:
            sys.exit(f"Expected {expected} distinct tasks. See {job / 'lock.json'}")
    else:
        expected = 1
        remaining = {selected_task}
    for path in sorted(job.glob("*/result.json")):
        result = json.loads(path.read_text())
        task = result["task_name"].split("/")[-1]
        if task not in remaining:
            sys.exit(f"Unexpected or duplicate trial in {path}")
        if not result["reward_valid"]:
            sys.exit(f"Invalid reward. See {path}")
        error = result["exception_info"]
        if error and (smoke or error["exception_type"] != "AgentTimeoutError"):
            sys.exit(f"Trial failed. See {path}")
        if error:
            reward = result["verifier_result"]["rewards"]["reward"]
            print(f"{task} timed out. Harbor recorded reward {reward}.")
        if smoke:
            answer = path.parent / "agent/answer.txt"
            if not answer.exists() or answer.read_text().strip() != "MLA_SMOKE_OK":
                sys.exit(f"Tool round trip failed. See {path.parent / 'agent'}")
        remaining.remove(task)
    if remaining:
        sys.exit(f"Missing trials in {job} for {', '.join(sorted(remaining))}")
    if smoke:
        print(f"Tool round trip and verifier completed for {expected} task(s).")


def main():
    args = parse_args()
    if not (BUILD / "dist/my-little-agent").is_file():
        sys.exit("Run benchmarks/harbor/build.sh first")
    if args.smoke:
        print("Infrastructure check only. Ignore task scores.", flush=True)
        settings = {"model": "mla-smoke", "contextSize": 16384, "maxTurns": 2}
    else:
        try:
            settings = json.loads(args.config.read_text())
        except (OSError, ValueError) as error:
            sys.exit(str(error))
        if not isinstance(settings, dict) or not all(settings.get(k) for k in ("model", "contextSize")):
            sys.exit("Specify model and contextSize in the configuration")

    gateway = subprocess.check_output(
        ["docker", "network", "inspect", "bridge", "--format", "{{(index .IPAM.Config 0).Gateway}}"],
        text=True,
    ).strip()
    jobs = BUILD / ("smoke-jobs" if args.smoke else "jobs")
    name = datetime.now().strftime("%Y-%m-%d__%H-%M-%S-%f")
    command = [
        str(Path(sys.executable).with_name("harbor")), "run",
        "-e", "docker", "-a", "agent:MyLittleAgent", "-m", settings["model"],
        "-n", str(args.concurrency), "-k", "1", "--max-retries", "0",
        "--jobs-dir", str(jobs), "--job-name", name, "-d", DATASET,
    ]
    if args.task is not None:
        command += ["-i", f"terminal-bench/{args.task}"]
    elif not args.smoke:
        print(f"Evaluating {DATASET_SIZE - len(SMOKE_ONLY)}/{DATASET_SIZE} tasks.", flush=True)
        print(f"Skipping smoke-only tasks: {', '.join(SMOKE_ONLY)}", flush=True)
        for task in SMOKE_ONLY:
            command += ["-x", f"terminal-bench/{task}"]

    try:
        asyncio.run(prepare_tasks(args.task, args.smoke))
    except RuntimeError as error:
        sys.exit(str(error))

    with tempfile.TemporaryDirectory() as tmp, relay(gateway, settings, args.smoke) as (url, token):
        config = Path(tmp) / "settings.json"
        options = {key: settings[key] for key in AGENT_SETTINGS if key in settings}
        config.write_text(json.dumps(dict(options, baseUrl=url, apiKey=token)))
        env = dict(
            os.environ,
            MLA_SETTINGS=str(config),
            HARBOR_TELEMETRY="0",
            LITELLM_LOCAL_MODEL_COST_MAP="True",
            PYTHONPATH=str(HERE),
            PYTHONDONTWRITEBYTECODE="1",
        )
        status = subprocess.call(command, env=env)
        if status:
            sys.exit(status)
    check_results(jobs / name, args.task, args.smoke)


if __name__ == "__main__":
    main()
