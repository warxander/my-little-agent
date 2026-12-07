#include <mla/compact_tool.hpp>

#include <boost/json/parse.hpp>

#include <utility>

namespace mla
{
	boost::json::object compact_tool_definition()
	{
		return { { "type", "function" }, { "name", CompactToolName },
			{ "description",
				"Use the current request, conversation, and the latest [SESSION_USAGE_CONTEXT] when present to decide "
				"whether to compact. If needed, call this tool by itself with a summary." },
			{ "parameters",
				{ { "type", "object" },
					{ "properties",
						{ { "summary",
							{ { "type", "string" },
								{ "description",
									"Summarize earlier conversation and task progress, including relevant tool "
									"results, constraints, and remaining work. The agent retains the active user "
									"request separately." } } } } },
					{ "required", boost::json::array { "summary" } }, { "additionalProperties", false } } },
			{ "strict", true } };
	}

	void force_compact_tool(boost::json::object& request)
	{
		request.at("input").as_array().push_back({ { "role", "user" },
			{ "content",
				"Summarize the conversation so far with compact. The preceding user request will be kept." } });
		request["tools"] = boost::json::array { compact_tool_definition() };
		request["tool_choice"] = { { "type", "function" }, { "name", CompactToolName } };
	}

	std::optional<boost::json::array> compacted_history(
		const boost::json::object& call, const boost::json::value& user_message)
	{
		auto arguments = boost::json::parse(call.at("arguments").as_string());
		auto& summary = arguments.at("summary").as_string();
		if (summary.find_first_not_of(" \t\r\n") == boost::json::string::npos)
			return std::nullopt;

		return boost::json::array { user_message, { { "role", "assistant" }, { "content", std::move(summary) } } };
	}
}
