#ifndef MLA_CONSOLE_UI_HPP
#define MLA_CONSOLE_UI_HPP

#include <mla/agent.hpp>

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <string_view>

namespace mla
{
	class console_ui
	{
	public:
		explicit console_ui(bool repl = false, bool manual_approval = false);
		~console_ui();

		console_ui(const console_ui&) = delete;
		console_ui& operator=(const console_ui&) = delete;

		bool is_repl() const noexcept { return _output == stdout; }
		std::string_view approval_mode() const noexcept { return _manual_approval ? "manual" : "auto"; }
		void operator()(agent_event event, std::string_view text);
		bool approve_bash(const bash_request& request, const std::stop_token& stop);

		void show_startup(const agent_config& config) const;
		void show_error(std::string_view message) noexcept;
		void show_message(std::string_view message);
		void show_system(std::string_view message) noexcept;

	private:
		void show_progress(std::string_view message, std::string_view suffix = {});
		void show_bash_command(std::string_view command);
		void clear_progress() noexcept;
		std::size_t terminal_columns() const noexcept;
		void show_text(std::FILE* stream, std::string_view message, std::string_view color) noexcept;

		std::FILE* _output;
		const bool _is_terminal;
		const bool _manual_approval;
		bool _progress_active = false;
		std::chrono::steady_clock::time_point _bash_started_at;
	};
}

#endif
