#ifndef MLA_SHELL_RUNNER_HPP
#define MLA_SHELL_RUNNER_HPP

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace mla
{
	using shell_command_handler = std::function<void(std::string_view)>;

	struct shell_command_result
	{
		std::string stdout_text;
		std::string stderr_text;
		std::optional<int> exit_code;
	};

	shell_command_result execute_bash_command(std::string_view command, std::chrono::steady_clock::time_point deadline,
		std::size_t max_output_length, const std::filesystem::path& working_directory,
		const shell_command_handler& on_command, std::stop_token stop);
}

#endif
