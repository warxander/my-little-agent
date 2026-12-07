#ifndef MLA_CONSOLE_UI_HPP
#define MLA_CONSOLE_UI_HPP

#include <cstddef>
#include <cstdio>
#include <string_view>

namespace mla
{
	class console_ui
	{
		std::FILE* const _output;
		const bool _verbose;
		const bool _interactive;
		bool _status_active = false;

	public:
		explicit console_ui(std::FILE* output = stderr, bool verbose = false);
		~console_ui();

		console_ui(const console_ui&) = delete;
		console_ui& operator=(const console_ui&) = delete;

		void show_error(std::string_view message, bool use_stderr = false) noexcept;
		void show_status(std::string_view message);
		void show_message(std::string_view message, bool append_newline = true) noexcept;
		void show_system(std::string_view message) noexcept;

		void show_bash_command(std::string_view command);
		void show_interrupted() noexcept { show_system("Interrupted"); }

	private:
		void finish_status() noexcept;
		std::size_t terminal_columns() const noexcept;
		void show_text(
			std::FILE* stream, std::string_view message, std::string_view color, bool append_newline = true) noexcept;
	};
}

#endif
