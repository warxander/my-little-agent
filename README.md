# MyLittleAgent

Minimalistic coding agent written in C++ for local models.

## Features

- OpenAI Responses API
- Small system prompt
- Single `bash` tool
- `MYLITTLEAGENT.md` from the working directory (falls back to `AGENTS.md`)

## Dependencies

- C++ 20 compiler
- CMake ≥ 3.20
- Boost ≥ 1.86 (tested on 1.90)
- OpenSSL
- Unix

## Example

```sh
cmake -S . -B build
cmake --build build
./build/my-little-agent -m "model-name" -c 16384 -p "Describe this project."
```

## CLI-only options

- `--config <path>` (defaults to `~/.my-little-agent/settings.json` if it exists)
- `--cwd <dir>` (defaults to the current directory)
- `--prompt <prompt>`, `-p` (use `-` for `stdin`)
- `--manual-approval`, `-a` (ask for approval before each Bash call)
- `--version`, `-v`
- `--help`, `-h`

## Settings

CLI options override the corresponding JSON settings.

| CLI | JSON key | Accepted values |
|---|---|---|
| `--model`, `-m` | `model` | Model name (required) |
| `--context-size`, `-c` | `contextSize` | Positive integer in tokens (required) |
| `--base-url`, `-b` | `baseUrl` | API base URL (default `http://127.0.0.1:8000/v1`) |
| `--api-key`, `-k` | `apiKey` | API key (empty by default) |
| `--max-turns` | `maxTurns` | Positive integer per task (unlimited by default) |
| `--bash-timeout` | `bashTimeout` | Maximum seconds per `bash` command. Use `0` for no user limit (default). |
| `--reserve-tokens` | `reserveTokens` | Non-negative integer below the context size. Defaults to 25% of the context size, capped at `16384`. Use `0` to disable automatic compaction. |
| `--temp`, `-t` | `temperature` | 0 to 2 |
| `--top-p` | `topP` | Greater than 0 and at most 1 |
| `--top-k` | `topK` | Integer ≥ −1 |
| `--min-p` | `minP` | 0 to 1 |
| `--seed` | `seed` | Integer |
| `--repetition-penalty` | `repetitionPenalty` | Positive number |
| `--presence-penalty` | `presencePenalty` | −2 to 2 |
| `--frequency-penalty` | `frequencyPenalty` | −2 to 2 |
| `--max-output-tokens` | `maxOutputTokens` | Positive integer per request |
| `--reasoning` | `reasoning` | `auto`, `low`, `medium`, `high`, `xhigh` |
| `--thinking` | `thinking` | `auto`, `on`, `off` or a JSON boolean |
| `--thinking-budget` | `thinkingBudget` | Non-negative integer |

## REPL Commands

- `/clear`
- `/compact`
- `/model <model>`
- `/once <prompt>`
- `/reasoning <auto|low|medium|high|xhigh>`
- `/thinking <auto|on|off>`.
- `/status`
- `/help`
- `/exit` (`/quit`)

Use `Ctrl + C` (`SIGINT`) to interrupt the current task.

## Design

### Security

By default, the agent runs Bash commands without asking. There is no sandbox.
For untrusted projects, run the agent in an isolated environment with limited file and network access.

### Bash tool

Each call starts a fresh, non-interactive shell in the working directory.
The model can request a timeout with `{"command": "ctest", "timeout": 60}`.
The agent keeps the beginning and end of long output.

### Loop detection

The agent keeps the last Bash calls for the current task.
It checks whether the most recent sequence of 1 to 3 items has repeated 3 times in a row, starting with the shortest sequence.

- **Exact repetition** compares each command and its visible result.
- **Possible loop** compares only results from commands that exit with a nonzero code and produce output. It skips successful calls, empty results and timeouts.

The agent warns the model and the CLI once per continuing cycle and keeps running.

### History compaction

When context runs low, the agent first tries to shorten older `bash` output.
If it still needs space, it asks the model to summarize earlier work.
The agent keeps all user messages verbatim and preserves the latest `bash` step of the current task, including the full model response and every command result.

## Benchmarks

[Run Terminal-Bench 2.1 with Harbor](benchmarks/harbor/README.md).
