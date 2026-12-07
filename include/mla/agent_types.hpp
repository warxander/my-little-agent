#ifndef MLA_AGENT_TYPES_HPP
#define MLA_AGENT_TYPES_HPP

#include <boost/url/url.hpp>

#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace mla
{
	struct agent_config
	{
		boost::urls::url api_base_url;
		std::string api_key_env;
		std::string model;
		std::uint64_t context_size = 0;
		std::filesystem::path working_directory;
		bool verbose = false;
		std::optional<std::uint64_t> max_turns;
	};

	enum class agent_event_type
	{
		message,
		bash_command,
		compaction,
		api_request,
		api_response
	};

	struct agent_event
	{
		agent_event_type type;
		std::string_view text;
	};

	using agent_event_handler = std::function<void(agent_event)>;

	struct agent_usage
	{
		std::chrono::seconds elapsed;
		std::optional<std::uint64_t> task_tokens;
		std::optional<double> task_cost;
		std::optional<std::uint64_t> context_tokens;
		std::uint64_t context_size;
	};

	struct agent_completion
	{
		agent_usage usage;
		std::string final_message;
	};

	struct agent_error
	{
		std::string message;
		bool use_stderr = false;
	};

	struct agent_interrupted final : std::exception
	{
		const char* what() const noexcept override { return "Interrupted"; }
	};

	using agent_result = std::variant<agent_completion, agent_error, agent_interrupted>;
	using agent_compact_result = std::variant<bool, agent_error, agent_interrupted>;
}

#endif
