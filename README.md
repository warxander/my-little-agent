# MyLittleAgent

Minimalistic coding agent written in C++.

## Key Concepts
- OpenAI Responses API
- Small system prompt
- Single shell tooll
- Context autocompacting
- `AGENTS.md` from the working directory

## Dependencies
- C++ 20 compiler
- CMake ≥ 3.20
- Boost ≥ 1.86 (tested on 1.90)
- Unix

## Example
`./my-little-agent -m <model> -c <context-size> -p <prompt>`

## CLI Options

- `--help`
- `--model <model>` (required)
- `--context-size <tokens>` (required)
- `--max-turns <n>` (defaults to unlimited)
- `--base-url <url>` (defaults to `http://127.0.0.1:8000/v1`)
- `--key-env <env-var>` (defaults to `OPENAI_API_KEY`)
- `--cwd <dir>` (defaults to the current directory)
- `--prompt <prompt>` (use `-` for `stdin`)
- `--verbose`

## REPL Commands

- `/clear`
- `/compact`
- `/model <model>`
- `/once <prompt>`
- `/reasoning <auto|low|medium|high|xhigh>`
- `/thinking <auto|on|off>`.
- `/status`
- `/options`

Use `Ctrl + C` (`SIGINT`) to interrupt the current task.
