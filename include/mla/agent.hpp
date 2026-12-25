#ifndef MLA_AGENT_HPP
#define MLA_AGENT_HPP

#include <boost/json/array.hpp>
#include <boost/url/url.hpp>

#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace mla
{
	struct bash_request
	{
		std::string_view command;
		std::string_view summary;
		std::uint32_t timeout;
	};

	using bash_approval_handler = std::function<bool(const bash_request&, const std::stop_token&)>;

	struct agent_config
	{
		boost::urls::url api_base_url;
		std::string api_key;
		std::string model;
		std::uint64_t context_size = 0;
		std::optional<std::uint64_t> reserve_tokens;
		std::filesystem::path working_directory;
		std::optional<std::uint64_t> max_turns;

		std::optional<double> temperature;
		std::optional<double> top_p;
		std::optional<std::int64_t> top_k;
		std::optional<double> min_p;
		std::optional<std::int64_t> seed;
		std::optional<double> repetition_penalty;
		std::optional<double> presence_penalty;
		std::optional<double> frequency_penalty;
		std::optional<std::uint64_t> max_output_tokens;
		std::string reasoning_effort;
		std::optional<bool> thinking;
		std::optional<std::uint64_t> thinking_budget;
		std::uint32_t bash_timeout = 0;
		bash_approval_handler approve_bash;
	};

	enum class agent_event
	{
		thinking,
		message,
		bash_command,
		bash_warning,
		compaction,
		bash_progress
	};

	using agent_event_handler = std::function<void(agent_event, std::string_view)>;

	struct agent_usage
	{
		std::uint64_t context_size;
		std::chrono::seconds elapsed {};
		std::uint64_t requests = 0;
		std::uint64_t compactions = 0;
		std::uint64_t summaries = 0;
		std::optional<std::uint64_t> input_tokens = 0;
		std::optional<std::uint64_t> output_tokens = 0;
		std::optional<std::uint64_t> cached_tokens = 0;
		std::optional<std::uint64_t> total_tokens = 0;
		std::optional<double> cost = 0.0;
		std::optional<std::uint64_t> context_tokens = std::nullopt;
		std::optional<std::uint64_t> peak_context_tokens = std::nullopt;
	};

	struct agent_interrupted final : std::exception
	{
		const char* what() const noexcept override { return "Interrupted"; }
	};

	class api_client;

	class agent
	{
	public:
		explicit agent(const agent_config& config);
		~agent();

		agent(agent&&) noexcept;
		agent& operator=(agent&&);

		agent make_temporary_session() const;

		void clear_history();
		bool compact_history(const agent_event_handler& on_event = {}, std::stop_token stop = {});

		void set_model(std::string_view model);
		void set_reasoning_effort(std::string_view effort);
		void set_thinking(std::optional<bool> enabled) noexcept { _config.thinking = enabled; }

		std::string_view model() const noexcept
		{
			return _model_override.empty() ? std::string_view(_config.model) : _model_override;
		}
		std::string_view reasoning_effort() const noexcept { return _config.reasoning_effort; }
		std::optional<bool> thinking() const noexcept { return _config.thinking; }

		const std::optional<agent_usage>& last_usage() const noexcept { return _last_usage; }

		std::string run(std::string_view prompt, const agent_event_handler& on_event = {}, std::stop_token stop = {});

	private:
		class task;

		agent_config _config;

		std::string _model_override;
		bool _temporary_session = false;

		std::unique_ptr<api_client> _api_client;

		boost::json::array _history;
		std::optional<agent_usage> _last_usage;
	};
}

#endif
