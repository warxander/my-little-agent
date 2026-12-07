#include <mla/agent.hpp>

#include <mla/interruption.hpp>

#include <boost/beast/http/status.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/scope/scope_exit.hpp>
#include <boost/scope/unique_fd.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

namespace
{
	constexpr std::string_view SystemPrompt = R"PROMPT(You are a coding agent. Complete the user's request.

For questions and reviews, inspect the relevant code and report your findings.
When asked to make changes, follow the project instructions, reuse existing
code where practical, and preserve unrelated changes.

Run focused checks for the behavior you changed. Report what you verified
and any checks you could not run. Keep the final answer concise.)PROMPT";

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

	std::string serialize_request(boost::json::object& request, boost::json::array& history)
	{
		auto& input = request.at("input").as_array();

		const auto first = input.insert(
			input.begin() + 1, std::make_move_iterator(history.begin()), std::make_move_iterator(history.end()));
		const auto last = first + static_cast<boost::json::array::difference_type>(history.size());

		const boost::scope::scope_exit restore_history([&]
		{
			std::move(first, last, history.begin());
			input.erase(first, last);
		});

		return boost::json::serialize(request);
	}
}

namespace mla
{
	void agent::context_usage::record(std::optional<std::uint64_t> tokens, std::optional<double> cost) noexcept
	{
		last_tokens = tokens.value_or(0);
		last_cost = cost;
		++turn_number;
	}

	void agent::context_usage::record_compaction() noexcept
	{
		record(std::nullopt, std::nullopt);
		reported_threshold = 0;
	}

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

			boost::json::object usage { { "total_tokens", last_tokens }, { "context_size", context_size },
				{ "turn_number", turn_number } };
			if (last_cost && std::isfinite(*last_cost))
				usage["cost"] = *last_cost;

			const auto measurement
				= "[SESSION_USAGE_CONTEXT]\n" + boost::json::serialize(usage) + "\n[/SESSION_USAGE_CONTEXT]";

			history.push_back({ { "role", "developer" }, { "content", measurement } });
			reported_threshold = percent;

			return;
		}
	}

	boost::json::object agent::make_request() const
	{
		std::string instructions { SystemPrompt };

		if (_project_instructions && !_project_instructions->contents.empty())
		{
			instructions += "\n\n[AGENTS_MD]\n";
			instructions += _project_instructions->contents;
			instructions += "\n[/AGENTS_MD]";
		}

		boost::json::object request { { "model", _model } };

		if (_temporary)
			request["store"] = false;

		request["input"].emplace_array().push_back({ { "role", "developer" }, { "content", instructions } });

		if (!_reasoning.empty())
			request["reasoning"] = { { "effort", _reasoning } };

		if (_thinking.has_value())
			request["chat_template_kwargs"] = { { "enable_thinking", *_thinking } };

		return request;
	}

	std::variant<agent::model_response, agent_error> agent::post_request(
		boost::json::object& request, const agent_event_handler& on_event, std::stop_token stop)
	{
		throw_if_interrupted(stop);

		const bool trace_api = _config.verbose && on_event;
		api_client::request_handler on_request;
		if (trace_api)
			on_request = [&on_event](std::string_view body) { on_event({ agent_event_type::api_request, body }); };

		const auto response = _api_client.post(serialize_request(request, _history), on_request, stop);

		if (trace_api)
			on_event({ agent_event_type::api_response, response.body() });

		throw_if_interrupted(stop);

		if (response.result() != boost::beast::http::status::ok)
			return agent_error { "HTTP " + std::to_string(response.result_int()) + '\n' + response.body() };

		auto result = boost::json::parse(response.body());

		throw_if_interrupted(stop);

		if (auto error = response_failure(result))
			return std::move(*error);

		model_response turn;
		turn.output = std::move(result.at("output").as_array());
		const auto* usage = result.as_object().if_contains("usage");
		if (!usage || !usage->is_object())
			return turn;

		const auto& fields = usage->as_object();
		if (const auto* tokens = fields.if_contains("total_tokens"))
		{
			if (tokens->is_uint64())
				turn.tokens = tokens->as_uint64();
			else if (tokens->is_int64() && tokens->as_int64() >= 0)
				turn.tokens = static_cast<std::uint64_t>(tokens->as_int64());
		}

		if (const auto* cost = fields.if_contains("cost"); cost && cost->is_number())
			turn.cost = cost->to_number<double>();

		return turn;
	}

	void agent::refresh_project_instructions()
	{
		const auto path = _config.working_directory / "AGENTS.md";
		const auto missing_file = [](int error) { return error == ENOENT || error == ENOTDIR; };
		const auto file_error = [&path](const char* message)
		{ return std::filesystem::filesystem_error(message, path, std::error_code(errno, std::generic_category())); };

		struct stat metadata {};
		const bool found = ::stat(path.c_str(), &metadata) == 0;

		if (!found && !missing_file(errno))
			throw file_error("Could not inspect AGENTS.md");

		if (!found || !S_ISREG(metadata.st_mode))
			return _project_instructions.reset();

		if (_project_instructions && same_file_version(_project_instructions->metadata, metadata))
			return;

		const boost::scope::unique_fd file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));

		if (!file)
		{
			if (!missing_file(errno))
				throw file_error("Could not open AGENTS.md");

			return _project_instructions.reset();
		}

		if (::fstat(file.get(), &metadata) == -1)
			throw file_error("Could not inspect AGENTS.md");

		if (!S_ISREG(metadata.st_mode))
			return _project_instructions.reset();

		std::string contents;
		std::array<char, BUFSIZ> buffer;

		while (const auto count = ::read(file.get(), buffer.data(), buffer.size()))
		{
			if (count > 0)
				contents.append(buffer.data(), static_cast<std::size_t>(count));
			else if (errno != EINTR)
				throw file_error("Could not read AGENTS.md");
		}

		_project_instructions.emplace(metadata, std::move(contents));
	}
}
