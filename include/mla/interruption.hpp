#ifndef MLA_INTERRUPTION_HPP
#define MLA_INTERRUPTION_HPP

#include <mla/agent_types.hpp>

#include <stop_token>

namespace mla
{
	inline void throw_if_interrupted(std::stop_token stop)
	{
		if (stop.stop_requested())
			throw agent_interrupted { };
	}
}

#endif
