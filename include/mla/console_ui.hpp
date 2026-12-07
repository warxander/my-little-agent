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

		void show_status(std::string_view message);
		void show_bash_command(std::string_view command);
		void show_error(std::string_view message, bool use_stderr = false) noexcept;
		void show_completion(std::string_view message) noexcept;
		void show_interrupted() noexcept;
		void finish_status() noexcept;

	private:
		std::size_t terminal_columns() const noexcept;
		void show_line(std::FILE* stream, std::string_view message, std::string_view color) noexcept;
	};
}

#endif
