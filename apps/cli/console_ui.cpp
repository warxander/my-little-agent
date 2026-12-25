#include "console_ui.hpp"

#include <mla/version.hpp>

#include <boost/json/serialize.hpp>
#include <boost/nowide/utf/utf.hpp>
#include <boost/scope/unique_fd.hpp>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <format>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace
{
	constexpr std::size_t MaxCommandPreviewBytes = 120;
	constexpr std::string_view TitleColor = "\x1b[36m";
	constexpr std::string_view SystemColor = "\x1b[32m";
	constexpr std::string_view StatusColor = "\x1b[90m";
	constexpr std::string_view DefaultColor = "\x1b[39m";
	constexpr int ApprovalPollMilliseconds = 100;

	bool is_terminal(int fd) noexcept
	{
		const auto* term = std::getenv("TERM");
		return isatty(fd) && (!term || std::string_view(term) != "dumb");
	}

	void write_text(std::FILE* stream, std::string_view text) noexcept
	{
		std::fwrite(text.data(), 1, text.size(), stream);
	}

	std::string_view utf8_byte_prefix(std::string_view text, std::size_t limit) noexcept
	{
		if (text.size() <= limit)
			return text;

		auto prefix_bytes = limit;

		while (prefix_bytes > 0 && boost::nowide::utf::utf_traits<char>::is_trail(text[prefix_bytes]))
			--prefix_bytes;

		return text.substr(0, prefix_bytes);
	}

	bool needs_terminal_escape(char32_t code_point) noexcept
	{
		return code_point < 0x20 || (code_point >= 0x7f && code_point <= 0x9f) || code_point == 0x061c
			|| (code_point >= 0x200b && code_point <= 0x200f) || (code_point >= 0x2028 && code_point <= 0x202e)
			|| (code_point >= 0x2060 && code_point <= 0x206f) || code_point == 0xfeff;
	}

	std::string terminal_text(std::string_view text, std::string_view line_prefix = {})
	{
		std::string result(line_prefix);
		result.reserve(line_prefix.size() + text.size());

		for (auto it = text.begin(); it != text.end();)
		{
			const auto start = it;
			const auto code_point = boost::nowide::utf::utf_traits<char>::decode(it, text.end());

			if (code_point == '\n')
				result.append("\n").append(line_prefix);
			else if (needs_terminal_escape(code_point))
				result += std::format("\\u{{{:04x}}}", code_point);
			else
				result.append(start, it);
		}

		return result;
	}

	std::string format_timeout(std::uint32_t seconds) { return seconds ? std::format("{}s", seconds) : "unlimited"; }

	std::string colored_text(std::string_view text, std::string_view color, bool use_color)
	{
		return use_color ? std::format("{}{}{}", color, text, DefaultColor) : std::string(text);
	}

	std::string format_panel(std::string_view title,
		std::initializer_list<std::pair<std::string_view, std::string_view>> fields, bool use_color)
	{
		const auto prefix = colored_text("  | ", StatusColor, use_color);
		auto panel = colored_text(title, TitleColor, use_color) + '\n';

		for (const auto& [label, value] : fields)
		{
			panel += colored_text(label, SystemColor, use_color);
			panel += '\n';
			panel += terminal_text(value, prefix);
			panel += '\n';
		}

		return panel;
	}

	void write_terminal(int fd, std::string_view text, const std::stop_token& stop)
	{
		while (!text.empty())
		{
			mla::throw_if_interrupted(stop);
			const auto written = ::write(fd, text.data(), text.size());

			if (written < 0 && errno == EINTR)
				continue;

			if (written <= 0)
				throw std::runtime_error("Could not display Bash approval request");

			text.remove_prefix(static_cast<std::size_t>(written));
		}
	}

	bool request_approval(int fd, bool use_color, const std::stop_token& stop)
	{
		if (::tcflush(fd, TCIFLUSH) != 0)
			throw std::runtime_error("Could not clear pending terminal input");

		write_terminal(fd, colored_text("Allow execution? [y/N] ", TitleColor, use_color), stop);
		pollfd terminal { fd, POLLIN, 0 };

		while (true)
		{
			mla::throw_if_interrupted(stop);
			const auto ready = ::poll(&terminal, 1, ApprovalPollMilliseconds);

			if (!ready || (ready < 0 && errno == EINTR))
				continue;

			if (ready < 0 || terminal.revents != POLLIN)
				throw std::runtime_error("Bash approval terminal unavailable");

			std::array<char, BUFSIZ> buffer;
			const auto count = ::read(fd, buffer.data(), buffer.size());

			if (count < 0 && errno == EINTR)
				continue;

			if (count <= 0)
				throw std::runtime_error("Could not read Bash approval");

			const std::string_view answer(buffer.data(), static_cast<std::size_t>(count));
			return answer == "y\n" || answer == "yes\n";
		}
	}
}

namespace mla
{
	console_ui::console_ui(bool repl, bool manual_approval)
		: _output(repl ? stdout : stderr)
		, _is_terminal(is_terminal(fileno(_output)))
		, _manual_approval(manual_approval)
	{
	}

	console_ui::~console_ui() { clear_progress(); }

	void console_ui::operator()(agent_event event, std::string_view text)
	{
		switch (event)
		{
			case agent_event::thinking:
				if (_is_terminal)
					show_progress("Thinking");

				break;

			case agent_event::message:
				if (is_repl())
					show_message(text);

				break;

			case agent_event::bash_command:
				_bash_started_at = std::chrono::steady_clock::now();
				show_bash_command(text);
				break;

			case agent_event::bash_progress:
				if (_is_terminal)
					show_bash_command(text);

				break;

			case agent_event::bash_warning:
				show_system(text);
				break;

			case agent_event::compaction:
				show_progress("Compacting history");
				break;
		}
	}

	bool console_ui::approve_bash(const bash_request& request, const std::stop_token& stop)
	{
		clear_progress();
		const boost::scope::unique_fd terminal(::open("/dev/tty", O_RDWR | O_CLOEXEC | O_NOCTTY));
		const auto fd = terminal.get();
		termios settings {};

		if (!terminal || ::tcgetpgrp(fd) != ::getpgrp() || ::tcgetattr(fd, &settings) != 0
			|| !(settings.c_lflag & ICANON))
			throw std::runtime_error("--manual-approval requires an interactive terminal to approve Bash calls");

		const bool use_color = is_terminal(fd);
		const auto panel = format_panel("Bash approval",
			{ { "Model summary", request.summary }, { "Command", request.command },
				{ "Timeout", format_timeout(request.timeout) } },
			use_color);
		write_terminal(fd, "\n", stop);
		write_terminal(fd, panel, stop);
		return request_approval(fd, use_color, stop);
	}

	void console_ui::show_startup(const agent_config& config) const
	{
		const auto panel = format_panel(std::format("MyLittleAgent {}\n", Version),
			{ { "Model", config.model }, { "Context size", std::format("{} tokens", config.context_size) },
				{ "Directory", config.working_directory.native() }, { "Approval mode", approval_mode() } },
			_is_terminal);
		write_text(_output, panel);
		std::fputc('\n', _output);
		std::fflush(_output);
	}

	void console_ui::show_error(std::string_view message) noexcept { show_text(stderr, message, "\x1b[31m"); }

	void console_ui::show_message(std::string_view message)
	{
		if (_manual_approval && isatty(STDOUT_FILENO))
			show_text(stdout, terminal_text(message), "\x1b[37m");
		else
			show_text(stdout, message, "\x1b[37m");
	}

	void console_ui::show_system(std::string_view message) noexcept { show_text(_output, message, SystemColor); }

	void console_ui::show_progress(std::string_view message, std::string_view suffix)
	{
		if (!_is_terminal)
		{
			show_text(_output, message, StatusColor);
			return;
		}

		const auto width = terminal_columns() - 1;
		suffix = suffix.substr(0, width);
		const auto available_columns = width - suffix.size();
		const bool show_ellipsis = message.size() > available_columns && available_columns >= 3;

		if (_progress_active)
			write_text(_output, "\r\x1b[2K");

		write_text(_output, StatusColor);
		write_text(_output, utf8_byte_prefix(message, show_ellipsis ? available_columns - 3 : available_columns));

		if (show_ellipsis)
			write_text(_output, "...");

		if (!suffix.empty())
			write_text(_output, suffix);

		write_text(_output, DefaultColor);
		std::fflush(_output);
		_progress_active = true;
	}

	void console_ui::show_bash_command(std::string_view command)
	{
		const auto preview = utf8_byte_prefix(command, MaxCommandPreviewBytes);
		auto message = "Running bash " + boost::json::serialize(preview);

		if (preview.size() < command.size())
			message += " ...";

		const auto elapsed
			= std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - _bash_started_at);
		const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(elapsed);

		if (minutes.count())
			show_progress(message, std::format(" ({}m {}s)", minutes.count(), (elapsed - minutes).count()));
		else if (elapsed.count())
			show_progress(message, std::format(" ({}s)", elapsed.count()));
		else
			show_progress(message);
	}

	void console_ui::clear_progress() noexcept
	{
		if (_progress_active)
		{
			_progress_active = false;
			write_text(_output, "\r\x1b[2K");
			std::fflush(_output);
		}
	}

	std::size_t console_ui::terminal_columns() const noexcept
	{
		winsize size {};
		return ioctl(fileno(_output), TIOCGWINSZ, &size) == 0 && size.ws_col ? size.ws_col : 80;
	}

	void console_ui::show_text(std::FILE* stream, std::string_view message, std::string_view color) noexcept
	{
		std::fflush(stdout);
		clear_progress();

		const bool use_color = stream == _output ? _is_terminal : is_terminal(fileno(stream));

		if (use_color)
			write_text(stream, color);

		write_text(stream, message);

		if (use_color)
			write_text(stream, DefaultColor);

		std::fputc('\n', stream);
		std::fflush(stream);
	}
}
