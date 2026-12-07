#include <mla/console_ui.hpp>

#include <mla/utf8.hpp>

#include <boost/json/serialize.hpp>

#include <cstdlib>

#include <sys/ioctl.h>
#include <unistd.h>

namespace
{
	constexpr std::size_t MaxCommandPreviewBytes = 120;
	constexpr std::string_view StatusColor = "\x1b[90m";

	bool is_terminal(std::FILE* stream) noexcept
	{
		const auto* term = std::getenv("TERM");
		return isatty(fileno(stream)) && (!term || std::string_view(term) != "dumb");
	}

	void write_text(std::FILE* stream, std::string_view text) noexcept
	{
		std::fwrite(text.data(), 1, text.size(), stream);
	}
}

namespace mla
{
	console_ui::console_ui(std::FILE* output, bool verbose)
		: _output(output)
		, _verbose(verbose)
		, _interactive(is_terminal(output))
	{
	}

	console_ui::~console_ui() { finish_status(); }

	void console_ui::show_error(std::string_view message, bool use_stderr) noexcept
	{
		show_text(use_stderr ? stderr : _output, message, "\x1b[31m");
	}

	void console_ui::show_status(std::string_view message)
	{
		const auto width = _verbose ? 0 : terminal_columns();
		if (width < 2)
		{
			show_text(_output, message, StatusColor);
			return;
		}

		std::fflush(stdout);
		if (_status_active)
			write_text(_output, "\r\x1b[2K");

		write_text(_output, StatusColor);

		const auto limit = width - 1;
		const bool show_ellipsis = message.size() > limit && limit >= 3;

		write_text(_output, utf8_byte_prefix(message, show_ellipsis ? limit - 3 : limit));
		if (show_ellipsis)
			write_text(_output, "...");

		write_text(_output, "\x1b[39m");

		std::fflush(_output);

		_status_active = true;
	}

	void console_ui::show_message(std::string_view message, bool append_newline) noexcept
	{
		show_text(stdout, message, "\x1b[37m", append_newline);
	}

	void console_ui::show_system(std::string_view message) noexcept { show_text(_output, message, "\x1b[32m"); }

	void console_ui::show_bash_command(std::string_view command)
	{
		const auto preview = _verbose ? command : utf8_byte_prefix(command, MaxCommandPreviewBytes);
		auto message = "Running bash " + boost::json::serialize(preview);

		if (preview.size() < command.size())
			message += " ...";

		show_status(message);
	}

	void console_ui::finish_status() noexcept
	{
		if (_status_active)
		{
			std::fputc('\n', _output);
			std::fflush(_output);
			_status_active = false;
		}
	}

	std::size_t console_ui::terminal_columns() const noexcept
	{
		winsize size {};
		return _interactive && ioctl(fileno(_output), TIOCGWINSZ, &size) == 0 ? size.ws_col : 0;
	}

	void console_ui::show_text(
		std::FILE* stream, std::string_view message, std::string_view color, bool append_newline) noexcept
	{
		std::fflush(stdout);
		finish_status();

		const bool use_color = stream == _output ? _interactive : is_terminal(stream);
		if (use_color)
			write_text(stream, color);

		write_text(stream, message);

		if (use_color)
			write_text(stream, "\x1b[39m");

		if (append_newline)
			std::fputc('\n', stream);
		std::fflush(stream);
	}
}
