#include <mla/shell_tool.hpp>

#include <mla/interruption.hpp>
#include <mla/utf8.hpp>

#include <boost/json/array.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

namespace
{
	constexpr std::int64_t DefaultOutputLength = 16 * 1024;
	constexpr std::int64_t MaxOutputLength = 10 * 1024 * 1024;

	constexpr auto DefaultTimeout = std::chrono::milliseconds(30000);

	boost::json::object execute_shell_action(const boost::json::object& action,
		const std::filesystem::path& working_directory, const mla::shell_command_handler& on_command,
		std::stop_token stop)
	{
		const auto& commands = action.at("commands").as_array();
		if (!std::ranges::all_of(commands, [](const auto& command) { return command.is_string(); }))
			throw std::runtime_error("Shell commands must be strings");

		const auto* timeout_ms = action.if_contains("timeout_ms");
		const auto* max_output_length = action.if_contains("max_output_length");

		const auto timeout = timeout_ms && !timeout_ms->is_null()
			? std::chrono::milliseconds(timeout_ms->to_number<std::chrono::milliseconds::rep>())
			: DefaultTimeout;

		const auto output_limit = max_output_length && !max_output_length->is_null()
			? std::clamp(max_output_length->to_number<std::int64_t>(), std::int64_t { 0 }, MaxOutputLength)
			: DefaultOutputLength;

		const auto now = std::chrono::steady_clock::now();
		const auto max_timeout
			= std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::time_point::max() - now);
		const auto deadline = now + std::clamp(timeout, std::chrono::milliseconds::zero(), max_timeout);
		auto remaining_output_length = static_cast<std::size_t>(output_limit);

		boost::json::object result;

		if (max_output_length)
			result["max_output_length"] = *max_output_length;

		auto& output = result["output"].emplace_array();
		output.reserve(commands.size());

		for (const auto& command : commands)
		{
			const auto command_result = mla::execute_bash_command(
				command.as_string().subview(), deadline, remaining_output_length, working_directory, on_command, stop);

			remaining_output_length -= mla::utf8_character_count(command_result.stdout_text)
				+ mla::utf8_character_count(command_result.stderr_text);

			auto outcome = command_result.exit_code
				? boost::json::object { { "type", "exit" }, { "exit_code", *command_result.exit_code } }
				: boost::json::object { { "type", "timeout" } };

			output.push_back(boost::json::object { { "stdout", command_result.stdout_text },
				{ "stderr", command_result.stderr_text }, { "outcome", std::move(outcome) } });
		}

		return result;
	}
}

namespace mla
{
	boost::json::object shell_tool_definition()
	{
		return { { "type", "shell" }, { "environment", { { "type", "local" } } } };
	}

	boost::json::object bash_function_definition()
	{
		return { { "type", "function" }, { "name", BashFunctionName },
			{ "description", "Run non-interactive Bash commands in the working directory." },
			{ "parameters",
				{ { "type", "object" },
					{ "properties",
						{ { "commands",
							  { { "type", "array" }, { "items", { { "type", "string" } } },
								  { "description", "Commands to run in order." } } },
							{ "timeout_ms",
								{ { "type", { "integer", "null" } },
									{ "description", "Real time limit in milliseconds; null for default." } } },
							{ "max_output_length",
								{ { "type", { "integer", "null" } },
									{ "description",
										"Maximum combined stdout and stderr length in UTF-8 characters; null for "
										"default." } } } } },
					{ "required", boost::json::array { "commands", "timeout_ms", "max_output_length" } },
					{ "additionalProperties", false } } },
			{ "strict", true } };
	}

	boost::json::object execute_shell_tool(const boost::json::object& call,
		const std::filesystem::path& working_directory, const shell_command_handler& on_command, std::stop_token stop)
	{
		throw_if_interrupted(stop);

		const auto& call_id = call.at("call_id").as_string();

		if (call.at("type").as_string() == "function_call")
		{
			boost::json::object result;

			try
			{
				const auto arguments = boost::json::parse(call.at("arguments").as_string());
				result = execute_shell_action(arguments.as_object(), working_directory, on_command, stop);
			}
			catch (const agent_interrupted&)
			{
				throw;
			}
			catch (const std::exception& ex)
			{
				result["error"] = std::string("Invalid Bash arguments. ") + ex.what();
			}

			return { { "type", "function_call_output" }, { "call_id", call_id },
				{ "output", boost::json::serialize(result) } };
		}

		const auto* environment = call.if_contains("environment");
		if (environment && !environment->is_null() && environment->at("type").as_string() != "local")
			throw std::runtime_error("Unsupported shell environment");

		auto result = execute_shell_action(call.at("action").as_object(), working_directory, on_command, stop);
		result["type"] = "shell_call_output";
		result["call_id"] = call_id;
		return result;
	}
}
