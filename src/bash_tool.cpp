#include "bash_tool.hpp"

#include "json.hpp"
#include "response.hpp"

#include <boost/json/array.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <iterator>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace
{
	constexpr std::size_t MinOutputBytes = 1024;
	constexpr std::string_view BashFunctionName = "bash";
	constexpr std::string_view BashDescription
		= "Run a command in a fresh, non-interactive Bash shell. Each call starts in the working directory. "
		  "File changes persist across calls. Changes to the current directory and shell variables do not. "
		  "Output capture ends when Bash exits. Redirect stdout and stderr of background jobs to a file. "
		  "Keep output focused. If it is truncated, read a smaller section.";
	constexpr auto MaxTimeoutSeconds = std::numeric_limits<std::uint32_t>::max();
	constexpr std::string_view InvalidSummary = "Expected a non-empty string field named summary without NUL bytes";
	constexpr std::size_t MaxSequenceLength = 3;
	constexpr std::size_t RepetitionCount = 3;
	constexpr std::size_t HistoryLimit = 18;
	static_assert(HistoryLimit >= MaxSequenceLength * RepetitionCount);

	std::size_t new_repetition(auto&& entries, std::size_t& period)
	{
		const auto previous = std::exchange(period, 0);
		const auto size = static_cast<std::size_t>(std::ranges::distance(entries));
		const auto first = entries.begin();

		for (std::size_t length = 1; length <= MaxSequenceLength; ++length)
		{
			const auto count = length * RepetitionCount;

			if (size < count)
				break;

			const auto second = std::next(first, std::ptrdiff_t(length));
			const auto last = std::next(first, std::ptrdiff_t(count - length));

			if (std::equal(first, last, second))
			{
				period = length;
				return previous == length ? 0 : length;
			}
		}

		return 0;
	}

	bool valid_text(const boost::json::value* field)
	{
		return field && field->is_string() && field->as_string().find('\0') == boost::json::string::npos
			&& field->as_string().find_first_not_of(" \t\r\n\f\v") != boost::json::string::npos;
	}

	boost::json::string serialize_output(const auto& result)
	{
		boost::json::string output;
		mla::serialize_chunks(result, [&](std::string_view chunk) { output += chunk; });
		return output;
	}

	boost::json::object call_output(std::string_view id, const boost::json::object& result)
	{
		return { { "type", "function_call_output" }, { "call_id", id }, { "output", serialize_output(result) } };
	}
}

namespace mla
{
	boost::json::object bash_function_definition(bool require_summary)
	{
		const boost::json::object timeout { { "type", "integer" }, { "minimum", 0 }, { "maximum", MaxTimeoutSeconds },
			{ "description",
				"Optional timeout in seconds. Omit or use 0 for no additional limit. The user's limit always "
				"applies." } };

		boost::json::object properties { { "command", { { "type", "string" } } }, { "timeout", timeout } };
		boost::json::array required { "command" };

		if (require_summary)
		{
			properties["summary"] = { { "type", "string" },
				{ "description",
					"Briefly explain what the command does and why in the user's language. "
					"Mention file changes, deletions, network access and other side effects." } };
			required.emplace_back("summary");
		}

		return { { "type", "function" }, { "name", BashFunctionName }, { "description", BashDescription },
			{ "parameters",
				{ { "type", "object" }, { "properties", std::move(properties) }, { "required", std::move(required) },
					{ "additionalProperties", false } } },
			{ "strict", false } };
	}

	boost::json::string shorten_bash_output(const boost::json::string& output)
	{
		if (output.size() < MinOutputBytes)
			return {};

		boost::system::error_code ec;
		auto result = boost::json::parse(output, ec);

		if (ec || !result.is_object())
			return {};

		const auto* exit_code = result.find_pointer("/outcome/exit_code", ec);
		auto* stdout_field = result.as_object().if_contains("stdout");

		if (!exit_code || *exit_code != 0 || !stdout_field || !stdout_field->is_string()
			|| stdout_field->as_string().size() < MinOutputBytes)
			return {};

		*stdout_field = "[Earlier stdout omitted during compaction]";
		result.as_object()["truncated"] = true;
		return serialize_output(result);
	}

	std::string bash_repetition_tracker::observe(const std::string& command, bash_result result, std::uint32_t timeout)
	{
		const auto elapsed_timeout = result.exit_code ? 0u : timeout;
		_history.push_front({ command, std::move(result), elapsed_timeout });

		if (_history.size() > HistoryLimit)
			_history.pop_back();

		const auto commands = new_repetition(_history, _command_period);
		std::size_t failures = 0;

		if (_history.front().is_failure())
		{
			auto results = _history | std::views::filter(&entry::is_failure) | std::views::transform(&entry::result);
			failures = new_repetition(results, _failure_period);
		}

		if (commands == 1)
			return std::format(
				"The same Bash command returned the same visible result {} times in a row.", RepetitionCount);

		if (commands)
			return std::format(
				"The same sequence of {} Bash commands returned identical visible results {} times in a row.", commands,
				RepetitionCount);

		if (failures == 1)
			return std::format("The same failure occurred {} times. You may be stuck in a loop.", RepetitionCount);

		if (failures)
			return std::format("The same sequence of {} failures occurred {} times. You may be stuck in a loop.",
				failures, RepetitionCount);

		return {};
	}

	bool bash_repetition_tracker::entry::is_failure() const
	{
		return result.exit_code && *result.exit_code != 0
			&& (!result.stdout_text.empty() || !result.stderr_text.empty());
	}

	bash_call::bash_call(const boost::json::value& item)
		: _id(response_string(item, "call_id"))
	{
		if (_id.empty())
			throw std::runtime_error("Invalid API response: empty call_id");

		const auto name = response_string(item, "name");

		if (name != BashFunctionName)
			throw std::runtime_error("Unsupported function_call named " + boost::json::serialize(name));

		boost::system::error_code ec;
		const auto arguments = boost::json::parse(response_string(item, "arguments"), ec);

		if (ec || !arguments.is_object())
		{
			_error = "Expected a JSON object with Bash arguments";
			return;
		}

		const auto& fields = arguments.as_object();
		const auto* command = fields.if_contains("command");
		const auto* summary = fields.if_contains("summary");
		const auto* timeout = fields.if_contains("timeout");

		if (!valid_text(command))
		{
			_error = "Expected a non-empty string field named command without NUL bytes";
			return;
		}

		if (fields.size() != 1u + (summary ? 1u : 0u) + (timeout ? 1u : 0u))
		{
			_error = "Unexpected Bash argument";
			return;
		}

		if (summary && !valid_text(summary))
		{
			_error = InvalidSummary;
			return;
		}

		if (timeout)
		{
			_timeout = timeout->to_number<std::uint32_t>(ec);

			if (ec || !(timeout->is_int64() || timeout->is_uint64()))
			{
				_error = "Expected timeout to be a non-negative integer in seconds up to 4294967295";
				return;
			}
		}

		_command = command->as_string().subview();

		if (summary)
			_summary = summary->as_string().subview();
	}

	boost::json::object bash_call::execute(const agent_config& config, bash_repetition_tracker& repetitions,
		const agent_event_handler& on_event, const std::stop_token& stop) const
	{
		throw_if_interrupted(stop);

		const auto fail = [&](std::string_view error)
		{
			repetitions = {};
			return call_output(_id, { { "error", error } });
		};

		if (!_error.empty())
			return fail(_error);

		if (config.approve_bash && _summary.empty())
			return fail(InvalidSummary);

		if (!config.approve_bash && !_summary.empty())
			return fail("Only command and timeout are supported");

		const auto timeout
			= config.bash_timeout && (!_timeout || config.bash_timeout < _timeout) ? config.bash_timeout : _timeout;

		if (config.approve_bash)
		{
			const bool approved = config.approve_bash({ _command, _summary, timeout }, stop);
			throw_if_interrupted(stop);

			if (!approved)
				return fail("The user denied execution of this command.");
		}

		if (on_event)
			on_event(agent_event::bash_command, _command);

		auto result
			= execute_bash_command(_command, config.working_directory, std::chrono::seconds(timeout), on_event, stop);
		boost::json::object output;
		output.reserve(4);
		output["stdout"] = result.stdout_text;
		output["stderr"] = result.stderr_text;
		output["truncated"] = result.truncated;
		output["outcome"] = result.exit_code
			? boost::json::object { { "type", "exit" }, { "exit_code", *result.exit_code } }
			: boost::json::object { { "type", "timeout" }, { "seconds", timeout } };

		const auto warning = repetitions.observe(_command, std::move(result), timeout);

		if (!warning.empty())
		{
			output["warning"] = warning;

			if (on_event)
				on_event(agent_event::bash_warning, warning);
		}

		return call_output(_id, output);
	}
}
