#ifndef MLA_BASH_TOOL_HPP
#define MLA_BASH_TOOL_HPP

#include <mla/agent.hpp>

#include "bash_runner.hpp"

#include <boost/json/object.hpp>
#include <boost/json/string.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <stop_token>
#include <string>
#include <string_view>

namespace mla
{
	boost::json::object bash_function_definition(bool require_summary);
	boost::json::string shorten_bash_output(const boost::json::string& output);

	class bash_repetition_tracker
	{
	public:
		std::string observe(const std::string& command, bash_result result, std::uint32_t timeout);

	private:
		struct entry
		{
			std::string command;
			bash_result result;
			std::uint32_t timeout;

			bool operator==(const entry&) const = default;
			bool is_failure() const;
		};

		std::deque<entry> _history;
		std::size_t _command_period = 0;
		std::size_t _failure_period = 0;
	};

	class bash_call
	{
	public:
		explicit bash_call(const boost::json::value& item);

		boost::json::object execute(const agent_config& config, bash_repetition_tracker& repetitions,
			const agent_event_handler& on_event, const std::stop_token& stop) const;

	private:
		const std::string _id;
		std::string _command;
		std::string _summary;
		std::uint32_t _timeout = 0;
		std::string_view _error;
	};
}

#endif
