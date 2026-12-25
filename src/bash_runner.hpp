#ifndef MLA_BASH_RUNNER_HPP
#define MLA_BASH_RUNNER_HPP

#include <mla/agent.hpp>

#include <chrono>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>

namespace mla
{
	struct bash_result
	{
		std::string stdout_text;
		std::string stderr_text;
		std::optional<int> exit_code;
		bool truncated = false;

		bool operator==(const bash_result&) const = default;
	};

	bash_result execute_bash_command(const std::string& command, const std::filesystem::path& working_directory,
		std::chrono::seconds timeout, const agent_event_handler& on_event, const std::stop_token& stop);
}

#endif
