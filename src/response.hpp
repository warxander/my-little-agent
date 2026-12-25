#ifndef MLA_RESPONSE_HPP
#define MLA_RESPONSE_HPP

#include <boost/json/value.hpp>

#include <stdexcept>
#include <string>
#include <string_view>

namespace mla
{
	inline std::string_view response_string(const boost::json::value& item, std::string_view key)
	{
		const auto* field = item.is_object() ? item.as_object().if_contains(key) : nullptr;

		if (!field || !field->is_string())
			throw std::runtime_error("Invalid API response: expected string field " + std::string(key));

		return field->as_string().subview();
	}

	inline auto& response_array(auto& item, std::string_view key)
	{
		auto* field = item.is_object() ? item.as_object().if_contains(key) : nullptr;

		if (!field || !field->is_array())
			throw std::runtime_error("Invalid API response: expected array field " + std::string(key));

		return field->as_array();
	}
}

#endif
