#ifndef MLA_COMPACT_TOOL_HPP
#define MLA_COMPACT_TOOL_HPP

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>

#include <optional>
#include <string_view>

namespace mla
{
	inline constexpr std::string_view CompactToolName = "compact";

	boost::json::object compact_tool_definition();

	void force_compact_tool(boost::json::object& request);

	std::optional<boost::json::array> compacted_history(
		const boost::json::object& call, const boost::json::value& user_message);
}

#endif
