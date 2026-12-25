# Terminal-Bench 2.1

Run MyLittleAgent as a [Harbor installed agent](https://docs.harborframework.com/agents/custom-agents)
on [Terminal-Bench 2.1, revision 6](https://hub.harborframework.com/datasets/terminal-bench/terminal-bench-2-1/6).
Harbor runs one trial per selected task with the task's time limits and no trial retries.

## Setup

Run from the repository root on Linux x86-64 with local Docker Engine, BuildKit,
Docker Compose, curl, Python 3.12+ and pip with `--python` support.

```sh
python3 -m venv --without-pip build/harbor/venv
python3 -m pip --python build/harbor/venv install -r benchmarks/harbor/requirements.txt
benchmarks/harbor/build.sh
```

Re-run `build.sh` after changing C++ sources. It builds a static Release executable
in Docker and exports it to `build/harbor/dist/`. Set `JOBS` to adjust build parallelism.

## Select tasks

Omit the selector to run `fix-git`, or choose one of the following options.

| Option | Tasks |
|---|---|
| `--task NAME` | One exact name, e.g. `regex-log` or `terminal-bench/regex-log` |
| `--all` | All tasks available in the selected mode |

`--concurrency N` lets Harbor run up to N trials at a time. The default is 1.
Parallel trials share host resources and model server capacity. Record this value
when comparing runs because contention can affect timeouts.

Before starting trials, the runner caches missing task packages in
`~/.cache/harbor/tasks/`. It downloads up to 4 packages at a time regardless
of `--concurrency` and retries interrupted transfers twice. If a download still
fails, rerun the same command to reuse the packages already cached.

The integration check covers all 89 tasks with `--all --smoke`. Model evaluation
with `--all` covers 81 of 89 tasks. The runner lists the 8 smoke-only tasks
before starting. Report the model score as a subset result.

## Check the integration

```sh
build/harbor/venv/bin/python -B benchmarks/harbor/run.py --smoke
build/harbor/venv/bin/python -B benchmarks/harbor/run.py --smoke --all --concurrency 2
```

These runs skip your settings file. A local stub requests `printf mla-tool-ok`,
checks the result and returns `MLA_SMOKE_OK`. The runner checks the final answer
and verifier completion for each task. Expect zero task rewards. Harbor and the
verifiers still need internet access for downloads.

## Evaluate a model

```sh
build/harbor/venv/bin/python -B benchmarks/harbor/run.py --task regex-log
build/harbor/venv/bin/python -B benchmarks/harbor/run.py --all --concurrency 2
```

The runner reads [CLI settings](../../README.md#settings) from
`~/.my-little-agent/settings.json` on each run. Use `--config PATH` to select a
different file. Set `model`, `contextSize` and, if needed, `baseUrl` and `apiKey`.
The server must support the Responses API and function calls.

Keep the model server on the host or use a remote endpoint. A temporary HTTP
relay listens on the default Docker bridge gateway, which must be reachable
from task containers. The relay forwards requests to the configured model
and adds the API key on the host. Containers receive a temporary token.
Code in the container can spend model quota while the job runs. Use a dedicated
key with a budget limit. The agent executes Bash automatically. Task instructions
and command results go to the selected server.

## Results

Harbor writes jobs under `build/harbor/jobs/` and integration checks under
`build/harbor/smoke-jobs/`. Each job has a `result.json`. Each trial includes
`agent/agent.log`, `agent/answer.txt` and verifier output under `verifier/`.
A zero exit status means Harbor produced valid rewards for all expected tasks
without unexpected exceptions. When the agent runs out of time, Harbor grades
the files it left behind. The runner reports each timed-out task and accepts
its score if Harbor marks it valid. In smoke mode any timeout fails the check.

Check the rewards for task success. Report the model, generation settings,
agent revision, concurrency and task list alongside each result.
