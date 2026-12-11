#include <mla/agent.hpp>

#include <mla/compact_tool.hpp>
#include <mla/interruption.hpp>
#include <mla/shell_tool.hpp>

#include <boost/json/serialize.hpp>

#include <chrono>
#include <cstddef>
#include <exception>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

namespace
{
	enum class turn_tools
	{
		shell_only,
		shell_and_compact,
		compact_only
	};

	turn_tools configure_turn_tools(
		boost::json::object& request, bool has_uncompacted_history, bool compact_threshold_reached)
	{
		if (has_uncompacted_history && compact_threshold_reached)
		{
			mla::force_compact_tool(request);
			return turn_tools::compact_only;
		}

		static const boost::json::array shell_tools { mla::shell_tool_definition(), mla::bash_function_definition() };
		static const auto shell_and_compact_tools = []
		{
			auto definitions = shell_tools;
			definitions.push_back(mla::compact_tool_definition());
			return definitions;
		}();

		request["tools"] = has_uncompacted_history ? shell_and_compact_tools : shell_tools;
		return has_uncompacted_history ? turn_tools::shell_and_compact : turn_tools::shell_only;
	}

	void record_usage(mla::agent_usage& task, std::optional<std::uint64_t> tokens, std::optional<double> cost)
	{
		task.context_tokens = tokens;

		if (task.task_tokens && tokens && *tokens <= std::numeric_limits<std::uint64_t>::max() - *task.task_tokens)
			*task.task_tokens += *tokens;
		else
			task.task_tokens.reset();

		task.task_cost = task.task_cost && cost ? std::make_optional(*task.task_cost + *cost) : std::nullopt;
	}

	struct turn_output
	{
		const boost::json::object* compact_call = nullptr;
		std::vector<std::size_t> shell_calls;
		std::string final_message;

		std::optional<mla::agent_error> read(
			const boost::json::array& items, turn_tools tools, const mla::agent_event_handler& on_event)
		{
			for (std::size_t index = 0; index < items.size(); ++index)
			{
				const auto& item = items[index].as_object();
				const auto& type = item.at("type").as_string();
				const auto* function_name = type == "function_call" ? &item.at("name").as_string() : nullptr;

				if (function_name && *function_name == mla::CompactToolName)
				{
					if (compact_call)
						return mla::agent_error { "Call 'compact' by itself", true };

					compact_call = &item;
				}
				else if (type == "shell_call" || (function_name && *function_name == mla::BashFunctionName))
				{
					if (tools == turn_tools::compact_only)
						return mla::agent_error { "Received a tool call while tools were unavailable", true };

					shell_calls.push_back(index);
				}
				else if (function_name)
					return mla::agent_error {
						"Unsupported function_call named " + boost::json::serialize(item.at("name")) + '.', true
					};
				else if (type == "message" && tools != turn_tools::compact_only)
				{
					if (auto error = add_message(item, on_event))
						return error;
				}
			}

			if (compact_call)
			{
				if (tools == turn_tools::shell_only)
					return mla::agent_error { "Received 'compact' call while the tool was unavailable", true };

				if (!shell_calls.empty())
					return mla::agent_error { "Call 'compact' by itself", true };
			}
			else if (tools == turn_tools::compact_only)
				return mla::agent_error { "The model did not call compact" };

			return std::nullopt;
		}

	private:
		bool has_final_answer = false;

		std::optional<mla::agent_error> add_message(
			const boost::json::object& message, const mla::agent_event_handler& on_event)
		{
			const auto* phase_value = message.if_contains("phase");
			const auto* phase = phase_value ? phase_value->if_string() : nullptr;
			const bool is_final_answer = phase && *phase == "final_answer";
			const bool select_message = is_final_answer || (!has_final_answer && (!phase || *phase != "commentary"));

			if (select_message)
			{
				final_message.clear();
				has_final_answer = is_final_answer;
			}

			for (const auto& part : message.at("content").as_array())
			{
				const auto& type = part.at("type").as_string();
				if (type != "output_text" && type != "refusal")
					return mla::agent_error { "Unexpected content type: " + std::string(type.subview()) };

				const auto text = part.at(type == "output_text" ? "text" : "refusal").as_string().subview();
				if (select_message)
				{
					final_message += text;
					final_message += '\n';
				}

				if (on_event)
					on_event({ mla::agent_event_type::message, text });
			}

			return std::nullopt;
		}
	};
}

namespace mla
{
	agent_result agent::run(std::string_view prompt, const agent_event_handler& on_event, std::stop_token stop)
	try
	{
		const auto started_at = std::chrono::steady_clock::now();

		agent_usage task_usage { { }, 0, 0.0, { }, _config.context_size };

		const auto on_shell_command = on_event					   ? [&on_event](std::string_view command)
		{ on_event({ agent_event_type::bash_command, command }); } : shell_command_handler { };

		auto history = _history;
		auto previous_response_usage = _previous_response_usage;
		bool has_uncompacted_history = !history.empty();

		const boost::json::value user_message { { "role", "user" }, { "content", prompt } };
		history.push_back(user_message);

		const auto compact_threshold = _config.context_size - _config.context_size / 10;

		try
		{
			throw_if_interrupted(stop);

			refresh_project_instructions();

			auto turns_remaining = _config.max_turns;
			std::optional<std::string> final_message;

			while (!turns_remaining || *turns_remaining > 0)
			{
				throw_if_interrupted(stop);

				auto request = make_request(history, previous_response_usage);

				const bool compact_threshold_reached
					= response_tokens(&previous_response_usage).value_or(0) >= compact_threshold;
				const auto tools = configure_turn_tools(request, has_uncompacted_history, compact_threshold_reached);
				const bool forced_compaction = tools == turn_tools::compact_only;

				if (forced_compaction && on_event)
					on_event({ agent_event_type::compaction, { } });

				auto response = post_request(request, on_event, stop);
				if (auto* error = std::get_if<agent_error>(&response))
					return std::move(*error);

				if (turns_remaining)
					--*turns_remaining;

				auto& response_body = std::get<boost::json::object>(response);
				const auto* usage = response_usage(response_body);
				record_usage(task_usage, response_tokens(usage), response_cost(usage));

				auto& response_items = response_body.at("output").as_array();
				turn_output output;
				if (auto error = output.read(response_items, tools, on_event))
					return std::move(*error);

				if (output.compact_call)
				{
					has_uncompacted_history = false;

					if (auto compacted = compacted_history(*output.compact_call, user_message))
					{
						if (on_event && !forced_compaction)
							on_event({ agent_event_type::compaction, { } });

						history = std::move(*compacted);
						previous_response_usage.clear();
					}
					else if (forced_compaction)
						return agent_error { "The model returned an empty summary" };

					continue;
				}

				const auto response_start = history.size();
				const auto tool_results_start = response_start + response_items.size();

				history.reserve(tool_results_start + output.shell_calls.size());
				history.insert(history.end(), std::make_move_iterator(response_items.begin()),
					std::make_move_iterator(response_items.end()));

				try
				{
					for (const auto index : output.shell_calls)
						history.push_back(execute_shell_tool(history[response_start + index].as_object(),
							_config.working_directory, on_shell_command, stop));
				}
				catch (const agent_interrupted&)
				{
					const auto completed_calls = history.size() - tool_results_start;
					const auto kept_items = completed_calls > 0 ? output.shell_calls[completed_calls - 1] + 1 : 0;

					history.erase(
						history.begin() + (response_start + kept_items), history.begin() + tool_results_start);

					if (completed_calls > 0)
						previous_response_usage = usage ? *usage : boost::json::object { };

					throw;
				}

				previous_response_usage = usage ? *usage : boost::json::object { };

				if (!output.shell_calls.empty())
				{
					has_uncompacted_history = true;
					continue;
				}

				final_message = std::move(output.final_message);
				break;
			}

			task_usage.elapsed
				= std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_at);

			throw_if_interrupted(stop);

			_history = std::move(history);

			_previous_response_usage = std::move(previous_response_usage);
			_previous_usage = task_usage;

			if (!final_message)
				return agent_error { "Reached the maximum of " + std::to_string(*_config.max_turns) + " model turns" };

			return agent_completion { task_usage, std::move(*final_message) };
		}
		catch (const agent_interrupted& interrupted)
		{
			_history = std::move(history);
			_previous_response_usage = std::move(previous_response_usage);
			return interrupted;
		}
	}
	catch (const std::exception& ex)
	{
		return agent_error { ex.what(), true };
	}
}
