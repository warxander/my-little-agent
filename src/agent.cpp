#include <mla/agent.hpp>

#include <mla/compact_tool.hpp>
#include <mla/interruption.hpp>
#include <mla/shell_tool.hpp>

#include <boost/json/serialize.hpp>
#include <boost/scope/scope_exit.hpp>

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

		if (task.task_cost && cost)
			*task.task_cost += *cost;
		else
			task.task_cost.reset();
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
				std::optional<std::string_view> function_name;
				if (type == "function_call")
					function_name = item.at("name").as_string().subview();

				if (function_name == mla::CompactToolName)
				{
					if (compact_call)
						return mla::agent_error { "Call 'compact' by itself", true };

					compact_call = &item;
				}
				else if (type == "shell_call" || function_name == mla::BashFunctionName)
				{
					if (tools == turn_tools::compact_only)
						return mla::agent_error { "Received a tool call while tools were unavailable", true };

					shell_calls.push_back(index);
				}
				else if (function_name)
					return mla::agent_error {
						"Unsupported function_call named " + boost::json::serialize(*function_name) + '.', true
					};
				else if (type == "message" && tools != turn_tools::compact_only)
				{
					if (auto error = add_message(item, on_event))
						return error;
				}
			}

			if (compact_call && tools == turn_tools::shell_only)
				return mla::agent_error { "Received 'compact' call while the tool was unavailable", true };

			if (compact_call && !shell_calls.empty())
				return mla::agent_error { "Call 'compact' by itself", true };

			if (!compact_call && tools == turn_tools::compact_only)
				return mla::agent_error { "The model did not call compact" };

			return std::nullopt;
		}

	private:
		bool has_final_answer = false;

		std::optional<mla::agent_error> add_message(
			const boost::json::object& message, const mla::agent_event_handler& on_event)
		{
			std::string_view phase;
			if (const auto* phase_value = message.if_contains("phase"); phase_value && phase_value->is_string())
				phase = phase_value->as_string().subview();

			const bool is_final_answer = phase == "final_answer";
			const bool select_message = is_final_answer || (!has_final_answer && phase != "commentary");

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
	void agent::append_response(model_response& response, std::span<const std::size_t> shell_calls,
		const agent_event_handler& on_event, std::stop_token stop)
	{
		const shell_command_handler on_shell_command = [&on_event](std::string_view command)
		{
			if (on_event)
				on_event({ agent_event_type::bash_command, command });
		};

		const auto response_start = _history.size();
		const auto tool_results_start = response_start + response.output.size();

		_history.reserve(tool_results_start + shell_calls.size());
		_history.insert(_history.end(), std::make_move_iterator(response.output.begin()),
			std::make_move_iterator(response.output.end()));

		try
		{
			for (const auto index : shell_calls)
				_history.push_back(execute_shell_tool(
					_history[response_start + index].as_object(), _config.working_directory, on_shell_command, stop));
		}
		catch (const agent_interrupted&)
		{
			const auto completed_calls = _history.size() - tool_results_start;
			const auto kept_items = completed_calls > 0 ? shell_calls[completed_calls - 1] + 1 : 0;

			_history.erase(_history.begin() + (response_start + kept_items), _history.begin() + tool_results_start);

			if (completed_calls > 0)
				_context_usage.record(response.tokens, response.cost);

			throw;
		}

		_context_usage.record(response.tokens, response.cost);
	}

	agent_result agent::run(std::string_view prompt, const agent_event_handler& on_event, std::stop_token stop)
	{
		const auto original_size = _history.size();
		const auto original_usage = _context_usage;
		std::optional<boost::json::array> history_before_compaction;

		boost::scope::scope_exit rollback([&]
		{
			if (history_before_compaction)
				_history = std::move(*history_before_compaction);
			else
				_history.resize(original_size);

			_context_usage = original_usage;
		});

		try
		{
			const auto started_at = std::chrono::steady_clock::now();
			agent_usage task_usage { {}, 0, 0.0, {}, _config.context_size };
			const auto compact_threshold = _config.context_size - _config.context_size / 10;
			bool has_uncompacted_history = !_history.empty();
			_history.push_back({ { "role", "user" }, { "content", prompt } });
			throw_if_interrupted(stop);
			refresh_project_instructions();

			std::optional<std::string> final_message;
			for (std::uint64_t turn_index = 0; !_config.max_turns || turn_index < *_config.max_turns; ++turn_index)
			{
				throw_if_interrupted(stop);

				_context_usage.append(_history, _config.context_size);
				auto request = make_request();

				const bool compact_threshold_reached = _context_usage.last_tokens >= compact_threshold;
				const auto tools = configure_turn_tools(request, has_uncompacted_history, compact_threshold_reached);
				const bool forced_compaction = tools == turn_tools::compact_only;

				if (forced_compaction && on_event)
					on_event({ agent_event_type::compaction, {} });

				auto result = post_request(request, on_event, stop);
				if (auto* error = std::get_if<agent_error>(&result))
					return std::move(*error);

				auto& turn = std::get<model_response>(result);
				record_usage(task_usage, turn.tokens, turn.cost);
				turn_output output;
				if (auto error = output.read(turn.output, tools, on_event))
					return std::move(*error);

				if (!output.compact_call)
				{
					append_response(turn, output.shell_calls, on_event, stop);
					if (output.shell_calls.empty())
					{
						final_message = std::move(output.final_message);
						break;
					}

					has_uncompacted_history = true;
					continue;
				}

				has_uncompacted_history = false;

				const auto& user_message = _history[history_before_compaction ? 0 : original_size];
				auto compacted = compacted_history(*output.compact_call, user_message);
				if (!compacted)
				{
					if (forced_compaction)
						return agent_error { "The model returned an empty summary" };

					continue;
				}

				if (on_event && !forced_compaction)
					on_event({ agent_event_type::compaction, {} });

				if (!history_before_compaction)
				{
					_history.resize(original_size);
					history_before_compaction.emplace(std::move(_history));
				}

				_history = std::move(*compacted);
				_context_usage.record_compaction();
			}

			task_usage.elapsed
				= std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_at);

			throw_if_interrupted(stop);

			rollback.set_active(false);
			_previous_usage = task_usage;

			if (!final_message)
				return agent_error { "Reached the maximum of " + std::to_string(*_config.max_turns) + " model turns" };

			return agent_completion { task_usage, std::move(*final_message) };
		}
		catch (const agent_interrupted& interrupted)
		{
			rollback.set_active(false);
			return interrupted;
		}
		catch (const std::exception& ex)
		{
			return agent_error { ex.what(), true };
		}
	}
}
