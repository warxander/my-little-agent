#ifndef MLA_SHELL_TOOL_HPP
#define MLA_SHELL_TOOL_HPP

#include <mla/shell_runner.hpp>

#include <boost/json/object.hpp>

#include <filesystem>
#include <stop_token>
#include <string_view>

namespace mla
{
	inline constexpr std::string_view BashFunctionName = "bash";

	boost::json::object shell_tool_definition();
	boost::json::object bash_function_definition();

	boost::json::object execute_shell_tool(const boost::json::object& call,
		const std::filesystem::path& working_directory, const shell_command_handler& on_command = { },
		std::stop_token stop = { });
}

#endif
