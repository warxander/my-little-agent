#ifndef MLA_UTF8_HPP
#define MLA_UTF8_HPP

#include <cstddef>
#include <string>
#include <string_view>

namespace mla
{
	inline constexpr std::size_t MaxUtf8Width = 4;

	std::string_view utf8_byte_prefix(std::string_view text, std::size_t limit) noexcept;

	std::size_t utf8_character_count(std::string_view text) noexcept;
	std::size_t utf8_character_prefix_size(std::string_view text, std::size_t characters) noexcept;

	std::string sanitize_utf8(std::string_view text);
}

#endif
