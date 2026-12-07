#include <mla/agent.hpp>

#include <mla/compact_tool.hpp>
#include <mla/interruption.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <stdexcept>
#include <utility>

namespace mla
{
	agent::agent(const agent_config& config)
		: _config(config)
		, _model(config.model)
		, _api_client(config.api_base_url, config.api_key_env)
	{
		if (_config.context_size == 0)
			throw std::runtime_error("Context size must be positive");

		if (_config.max_turns == 0u)
			throw std::runtime_error("--max-turns must be positive");
	}

	agent agent::temporary_session() const
	{
		agent session(_config);

		session._model = _model;
		session._reasoning = _reasoning;
		session._thinking = _thinking;
		session._temporary = true;

		return session;
	}

	void agent::clear_history()
	{
		_history.clear();
		_context_usage = {};
		_previous_usage.reset();
	}

	agent_compact_result agent::compact_history(const agent_event_handler& on_event, std::stop_token stop)
	try
	{
		throw_if_interrupted(stop);

		const auto last_user_message
			= std::find_if(_history.crbegin(), _history.crend(), [](const boost::json::value& item)
		{
			const auto* role = item.as_object().if_contains("role");
			return role && *role == "user";
		});

		if (last_user_message == _history.crend())
			return false;

		const auto started_at = std::chrono::steady_clock::now();

		refresh_project_instructions();

		auto request = make_request();
		force_compact_tool(request);

		if (on_event)
			on_event({ agent_event_type::compaction, {} });

		auto result = post_request(request, on_event, stop);
		if (auto* error = std::get_if<agent_error>(&result))
			return std::move(*error);

		const auto& response = std::get<model_response>(result);
		const boost::json::object* compact_call = nullptr;

		for (const auto& value : response.output)
		{
			const auto& item = value.as_object();
			const auto& type = item.at("type").as_string();

			if (type == "function_call" && !compact_call && item.at("name").as_string() == CompactToolName)
				compact_call = &item;
			else if (type == "shell_call" || type == "function_call")
				return agent_error { "Expected a standalone compact call" };
		}

		if (!compact_call)
			return agent_error { "The model did not call compact" };

		auto history = compacted_history(*compact_call, *last_user_message);
		if (!history)
			return agent_error { "The model returned an empty summary" };

		const auto elapsed
			= std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_at);

		throw_if_interrupted(stop);

		_history = std::move(*history);

		_context_usage.record_compaction();
		_previous_usage
			= agent_usage { elapsed, response.tokens, response.cost, response.tokens, _config.context_size };

		return true;
	}
	catch (const agent_interrupted& interrupted)
	{
		return interrupted;
	}
	catch (const std::exception& ex)
	{
		return agent_error { ex.what(), true };
	}

	std::string_view agent::set_model(std::string_view model)
	{
		_model = model.empty() ? std::string_view(_config.model) : model;
		return _model;
	}

	void agent::set_reasoning(std::string_view reasoning) { _reasoning = reasoning; }
}
