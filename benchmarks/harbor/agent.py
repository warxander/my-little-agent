import os
import shlex
from pathlib import Path

from harbor.agents.installed.base import BaseInstalledAgent, with_prompt_template
from harbor.agents.options import InstalledAgentOptions
from harbor.environments.base import BaseEnvironment
from harbor.models.agent.context import AgentContext

BINARY = Path(__file__).resolve().parents[2] / "build/harbor/dist/my-little-agent"
EXECUTABLE = "/installed-agent/my-little-agent"
CONFIG = "/installed-agent/settings.json"
PROMPT = "/installed-agent/prompt.txt"


class MyLittleAgent(BaseInstalledAgent):
    options_model = InstalledAgentOptions

    @staticmethod
    def name() -> str:
        return "my-little-agent"

    def get_version_command(self) -> str:
        return f"{EXECUTABLE} --version"

    async def install(self, environment: BaseEnvironment) -> None:
        await environment.upload_file(BINARY, EXECUTABLE)
        await self.exec_as_root(environment, f"chmod 755 {EXECUTABLE}")

    async def configure(self, environment: BaseEnvironment) -> None:
        config = Path(os.environ["MLA_SETTINGS"]).read_text()
        await self._upload_config_text(
            environment, content=config, remote_path=CONFIG, filename="settings.json"
        )

    @with_prompt_template
    async def run(
        self, instruction: str, environment: BaseEnvironment, context: AgentContext
    ) -> None:
        await self._upload_config_text(
            environment, content=instruction, remote_path=PROMPT, filename="prompt.txt"
        )
        logs = shlex.quote(str(self.environment_logs_dir))
        await self.exec_as_agent(
            environment,
            f"{EXECUTABLE} --config {CONFIG} -p - < {PROMPT} "
            f"> {logs}/answer.txt 2> {logs}/agent.log",
        )
