# MyLittleAgent

## Project Overview
C++20 minimalistic coding agent based on OpenAI Responses API protocol, Boost libraries and single Bash tool. For local models.

## Commands
- **Build**. `cmake -S . -B build -DCMAKE_BUILD_TYPE=<Debug|Release> && cmake --build build` (defaults to `Debug`).
- **Run**. `./build/my-little-agent -m <model> -c <context-size> -p <prompt>`. Override default API URL with `--base-url <url>`.
- **Lint**. `cmake -S . -B build && git ls-files '*.cpp' '*.h' '*.hpp' | xargs clang-format -i && run-clang-tidy -p build -j$(nproc)`.

## Project Structure
Library sources and private headers are inside `src/`, public headers and templates are inside `include/mla/`, and the CLI is inside `apps/cli/`.

## Git Workflow
- **Commits**: Follow Conventional Commits (`<type>(<scope>): <subject>`). One logical change per commit.

## Code style
- Declaration order in `.cpp` and `.hpp` must match.
- Within each member/function group: `public`, `protected`, `private`; place `static` before non-static.
- Use `const` everywhere except by-value function arguments and pointers.
- Add blank lines around control-flow statements.
- Prefer constants in an anonymous namespace over function-local `static` variables.
- No comments.

## Boundaries
- **Never**. `git push --force`, `git reset --hard`, `rm -rf` outside `build/`.
- **Ask first**. When adding dependencies or editing project configuration.
- **Always**. Run `Lint` and `Build` commands before completing the task.
