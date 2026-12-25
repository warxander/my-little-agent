#include "utf8.hpp"

#include <boost/nowide/utf/convert.hpp>
#include <boost/nowide/utf/utf.hpp>

#include <algorithm>

namespace
{
	using utf8_traits = boost::nowide::utf::utf_traits<char>;
}

namespace mla
{
	std::string_view utf8_byte_prefix(std::string_view text, std::size_t limit) noexcept
	{
		if (text.size() <= limit)
			return text;

		auto prefix_bytes = limit;

		while (prefix_bytes > 0 && utf8_traits::is_trail(text[prefix_bytes]))
			--prefix_bytes;

		return text.substr(0, prefix_bytes);
	}

	std::size_t utf8_character_count(std::string_view text) noexcept
	{
		return static_cast<std::size_t>(std::ranges::count_if(text, utf8_traits::is_lead));
	}

	std::size_t utf8_character_prefix_size(std::string_view text, std::size_t characters) noexcept
	{
		for (std::size_t index = 0; index < text.size(); ++index)
		{
			if (utf8_traits::is_trail(text[index]))
				continue;

			if (characters == 0)
				return index;

			--characters;
		}

		return text.size();
	}

	std::string sanitize_utf8(std::string text)
	{
		for (auto it = text.cbegin(); it != text.cend();)
		{
			const auto code_point = utf8_traits::decode(it, text.cend());

			if (code_point == boost::nowide::utf::illegal || code_point == boost::nowide::utf::incomplete)
				return boost::nowide::utf::convert_string<char>(text);
		}

		return text;
	}
}
