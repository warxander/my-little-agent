#include <mla/agent.hpp>

#include <mla/interruption.hpp>

#include <boost/beast/http/status.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/scope/unique_fd.hpp>
#include <boost/system/error_code.hpp>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

namespace
{
	constexpr std::string_view SystemPrompt = R"PROMPT(You are a coding agent.
Your goal is to complete the task as efficiently as possible.
You decide how to approach the task and manage your context.

Guidelines:
- Use the supplied tools for file operations
- Keep edits minimal and precise; look for existing implementation or extension point first
- Verify your changes by running relevant tests or commands when possible
- Use `compact` tool when available if summarizing earlier work would help manage context
- Be concise)PROMPT";

	bool same_file_version(const struct stat& lhs, const struct stat& rhs)
	{
		const auto same_time = [](const auto& left, const auto& right)
		{ return left.tv_sec == right.tv_sec && left.tv_nsec == right.tv_nsec; };

		return lhs.st_dev == rhs.st_dev && lhs.st_ino == rhs.st_ino && lhs.st_size == rhs.st_size
#if defined(__APPLE__)
			&& same_time(lhs.st_mtimespec, rhs.st_mtimespec) && same_time(lhs.st_ctimespec, rhs.st_ctimespec);
#else
			&& same_time(lhs.st_mtim, rhs.st_mtim) && same_time(lhs.st_ctim, rhs.st_ctim);
#endif
	}

	std::optional<mla::agent_error> response_failure(const boost::json::value& response)
	{
		const auto* status_value = response.as_object().if_contains("status");
		if (!status_value)
			return mla::agent_error { "Missing status in response" };

		const auto& status = status_value->as_string();
		if (status == "completed")
			return std::nullopt;

		const bool incomplete = status == "incomplete";
		if (!incomplete && status != "failed")
			return mla::agent_error { "Unexpected status: " + std::string(status.subview()) };

		std::string error = incomplete ? "Incomplete response" : "Response failed";
		boost::system::error_code ec;

		if (const auto* detail
			= response.find_pointer(incomplete ? "/incomplete_details/reason" : "/error/message", ec);
			detail && detail->is_string())
			error.append(": ").append(detail->as_string().subview());

		return mla::agent_error { std::move(error) };
	}
}

namespace mla
{
	void agent::context_usage::append(boost::json::array& history, std::uint64_t context_size)
	{
		constexpr std::array thresholds { 85u, 80u, 70u };

		for (const auto percent : thresholds)
		{
			if (percent <= reported_threshold)
				return;

			const auto threshold = (context_size / 100) * percent + ((context_size % 100) * percent + 99) / 100;
			if (last_tokens < threshold)
				continue;

			const boost::json::object usage { { "total_tokens", last_tokens }, { "context_size", context_size } };
			const auto measurement
				= "[SESSION_USAGE_CONTEXT]\n" + boost::json::serialize(usage) + "\n[/SESSION_USAGE_CONTEXT]";

			history.push_back({ { "role", "developer" }, { "content", measurement } });
			reported_threshold = percent;

			return;
		}
	}

	boost::json::object agent::make_request(const boost::json::array& history) const
	{
		std::string instructions { SystemPrompt };

		if (_project_instructions && !_project_instructions->contents.empty())
		{
			instructions += "\n\n[AGENTS_MD]\n";
			instructions += _project_instructions->contents;
			instructions += "\n[/AGENTS_MD]";
		}

		boost::json::object request { { "model", _model } };

		auto& input = request["input"].emplace_array();
		input.reserve(history.size() + 1);
		input.push_back({ { "role", "developer" }, { "content", instructions } });
		input.insert(input.end(), history.begin(), history.end());

		if (!_reasoning.empty())
			request["reasoning"] = { { "effort", _reasoning } };

		return request;
	}

	std::variant<boost::json::object, agent_error> agent::post_request(
		const boost::json::object& request, const agent_event_handler& on_event, std::stop_token stop)
	{
		const bool trace_api = _config.verbose && on_event;
		const auto on_request = trace_api					   ? [&on_event](std::string_view body)
		{ on_event({ agent_event_type::api_request, body }); } : api_client::request_handler { };

		const auto response = _api_client.post(request, on_request, stop);

		if (trace_api)
			on_event({ agent_event_type::api_response, response.body() });

		throw_if_interrupted(stop);

		if (response.result() != boost::beast::http::status::ok)
			return agent_error { "HTTP " + std::to_string(response.result_int()) + '\n' + response.body() };

		auto result = boost::json::parse(response.body());

		throw_if_interrupted(stop);

		if (auto error = response_failure(result))
			return std::move(*error);

		return std::move(result.as_object());
	}

	const boost::json::object* agent::response_usage(const boost::json::object& response)
	{
		const auto* usage = response.if_contains("usage");
		return usage ? usage->if_object() : nullptr;
	}

	std::optional<std::uint64_t> agent::response_tokens(const boost::json::object* usage)
	{
		const auto* tokens = usage ? usage->if_contains("total_tokens") : nullptr;

		if (!tokens)
			return std::nullopt;

		if (const auto* count = tokens->if_uint64())
			return *count;

		const auto* count = tokens->if_int64();
		return count && *count >= 0 ? std::make_optional(static_cast<std::uint64_t>(*count)) : std::nullopt;
	}

	std::optional<double> agent::response_cost(const boost::json::object* usage)
	{
		const auto* cost = usage ? usage->if_contains("cost") : nullptr;
		return cost && cost->is_number() ? std::make_optional(cost->to_number<double>()) : std::nullopt;
	}

	void agent::refresh_project_instructions()
	{
		const auto path = _config.working_directory / "AGENTS.md";
		const auto missing_file = [](int error) { return error == ENOENT || error == ENOTDIR; };

		struct stat metadata { };
		const bool found = ::stat(path.c_str(), &metadata) == 0;

		if (!found && !missing_file(errno))
			throw std::filesystem::filesystem_error(
				"Could not inspect AGENTS.md", path, std::error_code(errno, std::generic_category()));

		if (!found || !S_ISREG(metadata.st_mode))
			return _project_instructions.reset();

		if (_project_instructions && same_file_version(_project_instructions->metadata, metadata))
			return;

		const boost::scope::unique_fd file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));

		if (!file)
		{
			if (!missing_file(errno))
				throw std::filesystem::filesystem_error(
					"Could not open AGENTS.md", path, std::error_code(errno, std::generic_category()));

			return _project_instructions.reset();
		}

		if (::fstat(file.get(), &metadata) == -1)
			throw std::filesystem::filesystem_error(
				"Could not inspect AGENTS.md", path, std::error_code(errno, std::generic_category()));

		if (!S_ISREG(metadata.st_mode))
			return _project_instructions.reset();

		std::string contents;
		std::array<char, BUFSIZ> buffer;

		while (const auto count = ::read(file.get(), buffer.data(), buffer.size()))
		{
			if (count > 0)
				contents.append(buffer.data(), static_cast<std::size_t>(count));
			else if (errno != EINTR)
				throw std::filesystem::filesystem_error(
					"Could not read AGENTS.md", path, std::error_code(errno, std::generic_category()));
		}

		_project_instructions.emplace(metadata, std::move(contents));
	}
}
