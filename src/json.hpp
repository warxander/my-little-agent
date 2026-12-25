#ifndef MLA_JSON_HPP
#define MLA_JSON_HPP

#include <boost/json/serializer.hpp>

#include <cstddef>
#include <string_view>

namespace mla
{
	inline void serialize_chunks(const auto& value, const auto& consume)
	{
		unsigned char storage[256];
		boost::json::serializer serializer({}, storage, sizeof(storage));
		serializer.reset(&value);
		char buffer[8192];

		while (!serializer.done())
			consume(serializer.read(buffer));
	}

	inline std::size_t serialized_size(const auto& value)
	{
		std::size_t size = 0;
		serialize_chunks(value, [&](std::string_view chunk) { size += chunk.size(); });
		return size;
	}
}

#endif
