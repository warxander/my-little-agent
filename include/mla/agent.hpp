#ifndef MLA_AGENT_HPP
#define MLA_AGENT_HPP

#include <mla/agent_types.hpp>
#include <mla/api_client.hpp>

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>

#include <sys/stat.h>

namespace mla
{
	class agent
	{
		struct project_instructions
		{
			struct stat metadata;
			std::string contents;
		};

		struct context_usage
		{
			std::uint64_t last_tokens = 0;
			std::optional<double> last_cost;
			std::uint64_t turn_number = 0;
			unsigned reported_threshold = 0;

			void record(std::optional<std::uint64_t> tokens, std::optional<double> cost) noexcept;
			void record_compaction() noexcept;
			void append(boost::json::array& history, std::uint64_t context_size);
		};

		const agent_config _config;
		std::string _model;
		std::string _reasoning;
		std::optional<bool> _thinking;
		bool _temporary = false;

		api_client _api_client;

		boost::json::array _history;
		context_usage _context_usage;
		std::optional<agent_usage> _previous_usage;
		std::optional<project_instructions> _project_instructions;

	public:
		explicit agent(const agent_config& config);

		agent temporary_session() const;

		void clear_history();
		agent_compact_result compact_history(const agent_event_handler& on_event = {}, std::stop_token stop = {});

		std::string_view set_model(std::string_view model);
		void set_reasoning(std::string_view reasoning);
		void set_thinking(std::optional<bool> enabled) noexcept { _thinking = enabled; }

		std::string_view model() const noexcept { return _model; }
		std::string_view reasoning() const noexcept { return _reasoning; }
		std::optional<bool> thinking() const noexcept { return _thinking; }

		const std::optional<agent_usage>& previous_usage() const noexcept { return _previous_usage; }

		agent_result run(std::string_view prompt, const agent_event_handler& on_event = {}, std::stop_token stop = {});

	private:
		struct model_response
		{
			boost::json::array output;
			std::optional<std::uint64_t> tokens;
			std::optional<double> cost;
		};

		boost::json::object make_request() const;
		std::variant<model_response, agent_error> post_request(
			boost::json::object& request, const agent_event_handler& on_event, std::stop_token stop);

		void append_response(model_response& response, std::span<const std::size_t> shell_calls,
			const agent_event_handler& on_event, std::stop_token stop);

		void refresh_project_instructions();
	};
}

#endif
