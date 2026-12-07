# MyLittleAgent

## Project Overview
C++20 minimalistic coding agent based on OpenAI Responses API protocol, Boost libraries and single Bash tool.

## Commands
- **Build**. `cmake -S . -B build -DCMAKE_BUILD_TYPE=<Debug|Release> && cmake --build build` (defaults to `Debug`).
- **Run**. `./build/my-little-agent -m <model> -c <context-size> -p <prompt>`. Override default API URL with `--base-url <url>`.
- **Test**. Run with available model and `-c 16384`. Example: `./build/my-little-agent -m gpt-4o-mini -c 16384 -p "hello"`.
- **Lint**. `cmake -S . -B build && git ls-files '*.cpp' '*.h' '*.hpp' | xargs clang-format -i && run-clang-tidy -p build -j$(nproc)`.

## Project Structure
Sources and private headers are inside `src/`, public headers are inside `include/mla`.

## Git Workflow
- **Commits**: Follow Conventional Commits (`<type>(<scope>): <subject>`). One logical change per commit.

## Boundaries
- **Never**. `git push --force`, `git reset --hard`, `rm -rf` outside `build/`.
- **Ask first**. When adding dependencies or editing project configuration.
- **Always**. Run `Lint` and `Build` commands before completing the task.
