#ifndef MLA_INTERRUPTION_HPP
#define MLA_INTERRUPTION_HPP

#include <exception>
#include <stop_token>

namespace mla
{
	struct agent_interrupted final : std::exception
	{
		const char* what() const noexcept override { return "Interrupted"; }
	};

	inline void throw_if_interrupted(const std::stop_token& stop)
	{
		if (stop.stop_requested())
			throw agent_interrupted {};
	}
}

#endif
