#include <mla/shell_runner.hpp>

#include <mla/interruption.hpp>
#include <mla/utf8.hpp>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancel_at.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/readable_pipe.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/circular_buffer.hpp>
#include <boost/process/v2/default_launcher.hpp>
#include <boost/process/v2/environment.hpp>
#include <boost/process/v2/process.hpp>
#include <boost/process/v2/start_dir.hpp>
#include <boost/process/v2/stdio.hpp>
#include <boost/scope/scope_exit.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

#include <unistd.h>

namespace
{
	constexpr std::string_view TruncatedMessage = "...[truncated]...";

	class output_capture
	{
		const std::size_t _byte_limit;
		std::string _head;
		boost::circular_buffer<char> _tail;
		bool _overflow = false;

	public:
		explicit output_capture(std::size_t max_output_length)
			: _byte_limit(max_output_length * mla::MaxUtf8Width)
			, _tail(_byte_limit ? _byte_limit / 2 + mla::MaxUtf8Width : 0)
		{
		}

		void append(std::string_view bytes)
		{
			const auto count = std::min(bytes.size(), _byte_limit - _head.size());
			_head.append(bytes.substr(0, count));

			if (_byte_limit)
				_tail.insert(_tail.end(), bytes.begin(), bytes.end());

			_overflow = _overflow || count < bytes.size();
		}

		std::string sanitized_text() const { return mla::sanitize_utf8(_head); }

		std::string limit_text(std::string output, std::size_t limit) const
		{
			const auto prefix_size = mla::utf8_character_prefix_size(output, limit);
			if (!_overflow && prefix_size == output.size())
				return output;

			if (limit <= TruncatedMessage.size() + 1)
			{
				output.resize(prefix_size);
				return output;
			}

			const auto half_size = (limit - TruncatedMessage.size()) / 2;
			const auto tail = _overflow ? mla::sanitize_utf8(std::string(_tail.begin(), _tail.end())) : std::string { };
			const std::string_view suffix = _overflow ? tail : output;
			const auto suffix_characters = mla::utf8_character_count(suffix);
			const auto tail_start
				= mla::utf8_character_prefix_size(suffix, suffix_characters - std::min(suffix_characters, half_size));

			auto truncated = output.substr(0, mla::utf8_character_prefix_size(output, half_size));
			truncated.append(TruncatedMessage);
			truncated.append(suffix.substr(tail_start));
			return truncated;
		}
	};

	boost::asio::awaitable<bool> capture_output(
		boost::asio::readable_pipe& pipe, output_capture& output, std::chrono::steady_clock::time_point deadline)
	{
		std::array<char, BUFSIZ> buffer;
		boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor);

		while (std::chrono::steady_clock::now() < deadline)
		{
			boost::system::error_code ec;

			const auto count = co_await pipe.async_read_some(boost::asio::buffer(buffer),
				boost::asio::cancel_at(timer, deadline, boost::asio::redirect_error(boost::asio::use_awaitable, ec)));

			output.append(std::string_view(buffer.data(), count));

			if (ec == boost::asio::error::eof || ec == boost::asio::error::broken_pipe)
				co_return true;

			if (ec == boost::asio::error::operation_aborted)
				co_return false;

			if (ec)
				throw boost::system::system_error(ec, "Reading Bash output");
		}
		co_return false;
	}

	boost::asio::awaitable<bool> capture_and_wait(boost::process::v2::process& proc,
		boost::asio::readable_pipe& stdout_pipe, boost::asio::readable_pipe& stderr_pipe, output_capture& stdout_capture,
		output_capture& stderr_capture, std::chrono::steady_clock::time_point deadline)
	{
		using namespace boost::asio::experimental::awaitable_operators;

		const auto [stdout_complete, stderr_complete] = co_await (capture_output(stdout_pipe, stdout_capture, deadline)
			&& capture_output(stderr_pipe, stderr_capture, deadline));

		if (!stdout_complete || !stderr_complete)
			co_return false;

		boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor);
		boost::system::error_code ec;

		co_await proc.async_wait(
			boost::asio::cancel_at(timer, deadline, boost::asio::redirect_error(boost::asio::use_awaitable, ec)));

		if (ec && ec != boost::asio::error::operation_aborted)
			throw boost::system::system_error(ec, "Waiting for Bash");

		co_return !ec;
	}

	struct create_process_group
	{
		boost::system::error_code on_exec_setup(boost::process::v2::default_process_launcher&,
			const boost::process::v2::filesystem::path&, const char* const*) const noexcept
		{
			if (::setpgid(0, 0) == -1)
				return { errno, boost::system::system_category() };

			return { };
		}
	};
}

namespace mla
{
	shell_command_result execute_bash_command(std::string_view command, std::chrono::steady_clock::time_point deadline,
		std::size_t max_output_length, const std::filesystem::path& working_directory,
		const shell_command_handler& on_command, std::stop_token stop)
	{
		throw_if_interrupted(stop);

		if (std::chrono::steady_clock::now() >= deadline)
			return { };

		try
		{
			if (command.find('\0') != std::string_view::npos)
				throw std::runtime_error("Bash command contains a NUL byte");

			boost::asio::io_context ioc;

			if (on_command)
				on_command(command);

			const auto bash_path = boost::process::v2::environment::find_executable("bash");
			if (bash_path.empty())
				throw std::runtime_error("Bash executable not found");

			boost::asio::readable_pipe stdout_pipe(ioc);
			boost::asio::readable_pipe stderr_pipe(ioc);
			output_capture stdout_capture(max_output_length);
			output_capture stderr_capture(max_output_length);

			throw_if_interrupted(stop);

			boost::process::v2::process proc(ioc, bash_path, { "-c", std::string(command) },
				boost::process::v2::process_start_dir(working_directory.native()),
				boost::process::v2::process_stdio { nullptr, stdout_pipe, stderr_pipe }, create_process_group { });

			auto kill_group = [group_killed = false, process_group = proc.id()]() mutable noexcept
			{
				if (!std::exchange(group_killed, true))
					::killpg(process_group, SIGKILL);
			};

			const auto stop_process = [&proc, &kill_group]() noexcept
			{
				kill_group();
				boost::system::error_code ignored;
				proc.wait(ignored);
			};

			boost::scope::scope_exit stop_on_failure(stop_process);

			const std::stop_callback cancel_command(stop, [&]
			{
				boost::asio::post(ioc, [&]
				{
					kill_group();

					boost::system::error_code ignored;
					stdout_pipe.close(ignored);
					stderr_pipe.close(ignored);
				});
			});

			auto command_future = boost::asio::co_spawn(ioc,
				capture_and_wait(proc, stdout_pipe, stderr_pipe, stdout_capture, stderr_capture, deadline),
				boost::asio::use_future);

			ioc.run();

			throw_if_interrupted(stop);

			const bool timed_out = !command_future.get();
			if (timed_out)
				stop_process();

			stop_on_failure.set_active(false);

			auto stderr_text = stderr_capture.sanitized_text();
			const auto stderr_share = std::min(max_output_length / 2, utf8_character_count(stderr_text));

			auto stdout_text
				= stdout_capture.limit_text(stdout_capture.sanitized_text(), max_output_length - stderr_share);
			const auto stderr_limit = max_output_length - utf8_character_count(stdout_text);

			return { std::move(stdout_text), stderr_capture.limit_text(std::move(stderr_text), stderr_limit),
				timed_out ? std::nullopt : std::make_optional(proc.exit_code()) };
		}
		catch (const agent_interrupted&)
		{
			throw;
		}
		catch (const std::exception& ex)
		{
			auto error = sanitize_utf8(ex.what());
			error.resize(utf8_character_prefix_size(error, max_output_length));

			return { { }, std::move(error), -1 };
		}
	}
}
