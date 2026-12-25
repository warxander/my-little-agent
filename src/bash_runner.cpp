#include "bash_runner.hpp"

#include "utf8.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/readable_pipe.hpp>
#include <boost/asio/redirect_error.hpp>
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
#include <string_view>
#include <utility>

#include <sys/ioctl.h>
#include <unistd.h>

namespace
{
	constexpr std::size_t MaxOutputCharacters = 16 * 1024;
	constexpr auto ProgressDelay = std::chrono::seconds(2);
	constexpr std::string_view TruncatedMessage = "...[truncated]...";

	class output_capture
	{
	public:
		void append(std::string_view bytes)
		{
			const auto head_bytes = std::min(bytes.size(), MaxOutputBytes - _head.size());
			_head.append(bytes.substr(0, head_bytes));
			bytes.remove_prefix(head_bytes);

			if (bytes.empty())
				return;

			if (_tail.empty())
			{
				constexpr auto TailCapacityBytes = MaxOutputBytes / 2 + MaxUtf8Width;
				_tail.set_capacity(TailCapacityBytes);
				_tail.insert(_tail.end(), _head.end() - TailCapacityBytes, _head.end());
			}

			_tail.insert(_tail.end(), bytes.begin(), bytes.end());
		}

		std::string take_head() { return mla::sanitize_utf8(std::move(_head)); }

		std::string truncate_output(std::string output, std::string_view other_stream, bool& truncated) const
		{
			const auto character_limit
				= MaxOutputCharacters - std::min(MaxOutputCharacters / 2, mla::utf8_character_count(other_stream));

			if (_tail.empty() && mla::utf8_character_prefix_size(output, character_limit) == output.size())
				return output;

			truncated = true;
			const auto characters_per_side = (character_limit - TruncatedMessage.size()) / 2;
			const auto prefix_bytes = mla::utf8_character_prefix_size(output, characters_per_side);
			std::string truncated_output;
			truncated_output.reserve(std::min(output.size(), character_limit * MaxUtf8Width));
			truncated_output.append(output, 0, prefix_bytes).append(TruncatedMessage);

			if (!_tail.empty())
				output = mla::sanitize_utf8(std::string(_tail.begin(), _tail.end()));

			const auto character_count = mla::utf8_character_count(output);
			truncated_output.append(output,
				mla::utf8_character_prefix_size(
					output, character_count - std::min(character_count, characters_per_side)));
			return truncated_output;
		}

	private:
		static constexpr std::size_t MaxUtf8Width = 4;
		static constexpr std::size_t MaxOutputBytes = MaxOutputCharacters * MaxUtf8Width;

		std::string _head;
		boost::circular_buffer<char> _tail;
	};

	boost::asio::awaitable<void> capture_output(
		boost::asio::readable_pipe& pipe, output_capture& output, const bool& exited)
	{
		std::array<char, BUFSIZ> buffer;

		while (!exited)
		{
			boost::system::error_code ec;
			const auto bytes_read = co_await pipe.async_read_some(
				boost::asio::buffer(buffer), boost::asio::redirect_error(boost::asio::use_awaitable, ec));
			output.append(std::string_view(buffer.data(), bytes_read));

			if (ec == boost::asio::error::eof || ec == boost::asio::error::broken_pipe)
				co_return;

			if (exited && ec == boost::asio::error::operation_aborted)
				break;

			if (ec)
				throw boost::system::system_error(ec, "Reading Bash output");
		}

		if (!pipe.is_open())
			co_return;

		int pending = 0;

		if (::ioctl(pipe.native_handle(), FIONREAD, &pending) == -1)
			throw boost::system::system_error(errno, boost::system::generic_category(), "Checking Bash output");

		for (auto remaining = static_cast<std::size_t>(pending); remaining > 0;)
		{
			const auto bytes_read = pipe.read_some(boost::asio::buffer(buffer, remaining));
			output.append(std::string_view(buffer.data(), bytes_read));
			remaining -= bytes_read;
		}
	}

	boost::asio::awaitable<void> capture_and_wait(boost::process::v2::process& proc,
		boost::asio::readable_pipe& stdout_pipe, boost::asio::readable_pipe& stderr_pipe,
		output_capture& stdout_capture, output_capture& stderr_capture)
	{
		using namespace boost::asio::experimental::awaitable_operators;

		bool exited = false;
		const auto wait_for_exit = [&]() -> boost::asio::awaitable<void>
		{
			co_await proc.async_wait(boost::asio::use_awaitable);
			exited = true;

			if (stdout_pipe.is_open())
				stdout_pipe.cancel();

			if (stderr_pipe.is_open())
				stderr_pipe.cancel();
		};

		co_await (capture_output(stdout_pipe, stdout_capture, exited)
			&& capture_output(stderr_pipe, stderr_capture, exited) && wait_for_exit());
	}

	struct create_process_group
	{
		boost::system::error_code on_exec_setup(boost::process::v2::default_process_launcher&,
			const boost::process::v2::filesystem::path&, const char* const*) const noexcept
		{
			if (::setpgid(0, 0) == -1)
				return { errno, boost::system::system_category() };

			return {};
		}
	};
}

namespace mla
{
	bash_result execute_bash_command(const std::string& command, const std::filesystem::path& working_directory,
		std::chrono::seconds timeout, const agent_event_handler& on_event, const std::stop_token& stop)
	{
		throw_if_interrupted(stop);
		const auto started_at = std::chrono::steady_clock::now();
		const auto deadline = timeout.count() ? started_at + timeout : std::chrono::steady_clock::time_point::max();

		try
		{
			if (command.find('\0') != std::string::npos)
				throw std::runtime_error("Bash command contains a NUL byte");

			boost::asio::io_context ioc;
			const auto bash_path = boost::process::v2::environment::find_executable("bash");

			if (bash_path.empty())
				throw std::runtime_error("Bash executable not found");

			boost::asio::readable_pipe stdout_pipe(ioc);
			boost::asio::readable_pipe stderr_pipe(ioc);
			output_capture stdout_capture;
			output_capture stderr_capture;

			throw_if_interrupted(stop);

			boost::process::v2::process proc(ioc, bash_path, { "-c", command },
				boost::process::v2::process_start_dir(working_directory.native()),
				boost::process::v2::process_stdio { nullptr, stdout_pipe, stderr_pipe }, create_process_group {});

			auto kill_group = [group_killed = false, process_group_id = proc.id()]() mutable noexcept
			{
				if (!std::exchange(group_killed, true))
					::killpg(process_group_id, SIGKILL);
			};

			const auto stop_process = [&proc, &kill_group]() noexcept
			{
				kill_group();
				boost::system::error_code ignored;
				proc.wait(ignored);
			};

			boost::scope::scope_exit stop_on_failure(stop_process);

			const auto cancel = [&]
			{
				kill_group();

				boost::system::error_code ignored;
				stdout_pipe.close(ignored);
				stderr_pipe.close(ignored);
			};

			const std::stop_callback cancel_command(stop, [&] { boost::asio::post(ioc, cancel); });
			auto command_future = boost::asio::co_spawn(ioc,
				capture_and_wait(proc, stdout_pipe, stderr_pipe, stdout_capture, stderr_capture),
				boost::asio::use_future);

			auto next_progress = on_event ? started_at + ProgressDelay : std::chrono::steady_clock::time_point::max();

			while (true)
			{
				ioc.run_until(std::min(deadline, next_progress));

				if (ioc.stopped() || std::chrono::steady_clock::now() >= deadline)
					break;

				on_event(agent_event::bash_progress, command);
				next_progress = std::chrono::steady_clock::now() + std::chrono::seconds(1);
			}

			const bool timed_out = !ioc.stopped();

			if (timed_out)
			{
				cancel();
				ioc.run();
			}

			throw_if_interrupted(stop);

			if (timed_out)
				stop_process();
			else
				command_future.get();

			stop_on_failure.set_active(false);

			auto stderr_head = stderr_capture.take_head();
			bash_result result;
			result.stdout_text
				= stdout_capture.truncate_output(stdout_capture.take_head(), stderr_head, result.truncated);
			result.stderr_text
				= stderr_capture.truncate_output(std::move(stderr_head), result.stdout_text, result.truncated);

			if (!timed_out)
				result.exit_code = proc.exit_code();

			return result;
		}
		catch (const agent_interrupted&)
		{
			throw;
		}
		catch (const std::exception& ex)
		{
			auto error = sanitize_utf8(ex.what());
			const auto prefix_bytes = utf8_character_prefix_size(error, MaxOutputCharacters);
			const bool truncated = prefix_bytes < error.size();
			error.resize(prefix_bytes);
			return { {}, std::move(error), -1, truncated };
		}
	}
}
