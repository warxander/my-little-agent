#include <mla/utf8.hpp>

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
		auto size = std::min(text.size(), limit);
		while (size > 0 && size < text.size() && utf8_traits::is_trail(text[size]))
			--size;

		return text.substr(0, size);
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

	std::string sanitize_utf8(std::string_view text)
	{
		if (text.empty())
			return { };

		return boost::nowide::utf::convert_string<char>(text.data(), text.data() + text.size());
	}
}
