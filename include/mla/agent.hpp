#ifndef MLA_AGENT_HPP
#define MLA_AGENT_HPP

#include <mla/agent_types.hpp>
#include <mla/api_client.hpp>

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>

#include <cstdint>
#include <optional>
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
			unsigned reported_threshold = 0;

			void append(boost::json::array& history, std::uint64_t context_size);
		};

		const agent_config _config;
		std::string _model;
		std::string _reasoning;

		api_client _api_client;

		boost::json::array _history;
		context_usage _context_usage;
		std::optional<agent_usage> _previous_usage;
		std::optional<project_instructions> _project_instructions;

	public:
		explicit agent(const agent_config& config);

		void clear_history();
		agent_compact_result compact_history(const agent_event_handler& on_event = { }, std::stop_token stop = { });

		std::string_view set_model(std::string_view model);
		void set_reasoning(std::string_view reasoning);

		const std::optional<agent_usage>& previous_usage() const noexcept { return _previous_usage; }

		agent_result run(
			std::string_view prompt, const agent_event_handler& on_event = { }, std::stop_token stop = { });

	private:
		boost::json::object make_request(const boost::json::array& history) const;
		std::variant<boost::json::object, agent_error> post_request(
			const boost::json::object& request, const agent_event_handler& on_event, std::stop_token stop);

		static const boost::json::object* response_usage(const boost::json::object& response);
		static std::optional<std::uint64_t> response_tokens(const boost::json::object* usage);
		static std::optional<double> response_cost(const boost::json::object* usage);

		void refresh_project_instructions();
	};
}

#endif
