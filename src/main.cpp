#include <mla/agent.hpp>
#include <mla/console_ui.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/program_options/options_description.hpp>
#include <boost/program_options/parsers.hpp>
#include <boost/program_options/value_semantic.hpp>
#include <boost/program_options/variables_map.hpp>
#include <boost/url/parse.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <variant>

namespace
{
	enum class prompt_output
	{
		all_messages,
		final_message
	};

	class task_interrupt
	{
		std::stop_source _stop;
		boost::asio::io_context _io;
		boost::asio::signal_set _signals { _io, SIGINT };
		std::jthread _thread;

	public:
		task_interrupt()
		{
			_signals.async_wait([this](boost::system::error_code ec, int)
			{
				if (!ec)
					_stop.request_stop();
			});
			_thread = std::jthread([this] { _io.run(); });
		}

		~task_interrupt() { _io.stop(); }

		std::stop_token token() const noexcept { return _stop.get_token(); }
	};

	std::string read_stdin_prompt()
	{
		std::string prompt;
		std::array<char, BUFSIZ> buffer;

		while (const auto count = std::fread(buffer.data(), 1, buffer.size(), stdin))
			prompt.append(buffer.data(), count);

		if (std::ferror(stdin))
			throw std::runtime_error("Could not read prompt from stdin");

		return prompt;
	}

	std::string format_usage(const mla::agent_usage& usage)
	{
		constexpr std::string_view separator = "\t\t";
		const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(usage.elapsed);
		std::ostringstream status;

		status << std::setfill('0') << std::setw(2) << minutes.count() << ':' << std::setw(2)
			   << (usage.elapsed - minutes).count() << " minutes" << separator
			   << (usage.task_tokens ? std::to_string(*usage.task_tokens) : "?") << " tokens processed";

		if (usage.task_cost && std::isfinite(*usage.task_cost))
			status << separator << std::setprecision(8) << *usage.task_cost << " cost";

		status << separator << (usage.context_tokens ? std::to_string(*usage.context_tokens) : "?") << '/'
			   << usage.context_size << " total tokens (";

		if (usage.context_tokens)
			status << std::fixed << std::setprecision(0)
				   << 100.0 * static_cast<double>(*usage.context_tokens) / static_cast<double>(usage.context_size);
		else
			status << '?';
		status << "%)";

		return status.str();
	}

	void show_agent_event(mla::console_ui& ui, prompt_output output, mla::agent_event event)
	{
		switch (event.type)
		{
			case mla::agent_event_type::message:
				if (output == prompt_output::final_message)
					break;

				ui.finish_status();
				std::cout << event.text << '\n';
				break;

			case mla::agent_event_type::bash_command:
				ui.show_bash_command(event.text);
				break;

			case mla::agent_event_type::compaction:
				ui.show_status("Compacting context");
				break;

			case mla::agent_event_type::api_request:
			case mla::agent_event_type::api_response:
			{
				std::string trace
					= event.type == mla::agent_event_type::api_request ? "API request:\n" : "API response:\n";
				trace += event.text;
				ui.show_status(trace);
				break;
			}
		}
	}

	int run_prompt(mla::agent& agent, std::string_view prompt, mla::console_ui& ui, prompt_output output)
	{
		const task_interrupt interrupt;

		if (output == prompt_output::all_messages)
			ui.show_status("Thinking");

		const auto result = agent.run(
			prompt, [&ui, output](mla::agent_event event) { show_agent_event(ui, output, event); }, interrupt.token());

		if (std::holds_alternative<mla::agent_interrupted>(result))
		{
			ui.show_interrupted();
			return 128 + SIGINT;
		}

		if (const auto* error = std::get_if<mla::agent_error>(&result))
		{
			ui.show_error(error->message, error->use_stderr);
			return EXIT_FAILURE;
		}

		const auto& completion = std::get<mla::agent_completion>(result);
		if (output == prompt_output::final_message && !completion.final_message.empty())
		{
			ui.finish_status();
			std::cout << completion.final_message;
		}

		ui.show_completion(format_usage(completion.usage));
		return EXIT_SUCCESS;
	}

	bool run_repl_command(mla::agent& agent, const std::string& line, mla::console_ui& ui)
	{
		constexpr auto whitespace = " \t\r";

		const auto start = line.find_first_not_of(whitespace);
		if (start == std::string::npos || line[start] != '/')
			return false;

		const auto words = boost::program_options::split_unix(line, whitespace, "", "");
		const auto& command = words.front();

		if (command == "/model")
		{
			if (words.size() > 2)
				ui.show_error("Usage: /model [model]");
			else
			{
				const auto model = words.size() == 2 ? std::string_view(words[1]) : std::string_view { };
				ui.show_completion("Model set to " + std::string(agent.set_model(model)));
			}
		}
		else if (command == "/reasoning")
		{
			if (words.size() != 2)
				ui.show_error("Usage: /reasoning <reasoning>");
			else
			{
				agent.set_reasoning(words[1]);
				ui.show_completion("Reasoning effort set to " + words[1]);
			}
		}
		else if (command == "/clear" || command == "/compact" || command == "/status")
		{
			if (words.size() != 1)
				ui.show_error("Usage: " + command);
			else if (command == "/clear")
			{
				agent.clear_history();
				ui.show_completion("History cleared");
			}
			else if (command == "/compact")
			{
				const task_interrupt interrupt;

				const auto result = agent.compact_history([&ui](mla::agent_event event)
				{ show_agent_event(ui, prompt_output::all_messages, event); }, interrupt.token());

				if (std::holds_alternative<mla::agent_interrupted>(result))
					ui.show_interrupted();
				else if (const auto* error = std::get_if<mla::agent_error>(&result))
					ui.show_error(error->message);
				else
					ui.show_completion(std::get<bool>(result) ? "Context compacted" : "No history to compact");
			}
			else if (const auto& usage = agent.previous_usage())
				ui.show_completion(format_usage(*usage));
			else
				ui.show_completion("No previous usage");
		}
		else
			return false;

		return true;
	}

	int run_repl(mla::agent& agent, mla::console_ui& ui)
	{
		std::string prompt;

		while (true)
		{
			std::cout << ":> " << std::flush;
			if (!std::getline(std::cin, prompt))
				break;

			if (prompt.empty())
				continue;

			try
			{
				if (!run_repl_command(agent, prompt, ui))
					run_prompt(agent, prompt, ui, prompt_output::all_messages);
			}
			catch (const std::exception& ex)
			{
				ui.show_error(ex.what(), true);
			}
		}

		if (std::ferror(stdin) || std::cin.bad() || !std::cin.eof())
		{
			ui.show_error("Could not read prompt");
			return EXIT_FAILURE;
		}

		return EXIT_SUCCESS;
	}
}

int main(int argc, char* argv[])
try
{
	boost::program_options::options_description desc("Options");

	auto options = desc.add_options();
	options("help,h", "Show help");
	options("model,m", boost::program_options::value<std::string>()->required(), "Model");
	options("context-size,c", boost::program_options::value<std::uint64_t>()->required(), "Context size");
	options("max-turns", boost::program_options::value<std::uint64_t>(), "Maximum turns per task");
	options("base-url,b", boost::program_options::value<std::string>()->default_value("http://127.0.0.1:8000/v1"),
		"API base URL");
	options("key-env,k", boost::program_options::value<std::string>()->default_value("OPENAI_API_KEY"),
		"API key environment variable");
	options("cwd",
		boost::program_options::value<std::filesystem::path>()->default_value(std::filesystem::current_path()),
		"Working Directory");
	options("prompt,p", boost::program_options::value<std::string>(), "Single prompt");
	options("verbose,v", "Dump API requests/responses and full status messages");

	boost::program_options::variables_map vm;
	boost::program_options::store(boost::program_options::parse_command_line(argc, argv, desc), vm);

	if (vm.count("help"))
	{
		std::cout << desc;
		return EXIT_SUCCESS;
	}

	boost::program_options::notify(vm);

	const auto& working_directory = vm["cwd"].as<std::filesystem::path>();
	if (!std::filesystem::is_directory(working_directory))
		throw std::runtime_error("--cwd doesn't exist or is not a directory");

	const auto base_url = boost::urls::parse_uri(vm["base-url"].as<std::string>());
	if (!base_url)
		throw std::runtime_error("Invalid --base-url (expected an absolute HTTP or HTTPS URL)");

	const auto max_turns = vm.find("max-turns");
	const mla::agent_config config = { .api_base_url = boost::urls::url(*base_url),
		.api_key_env = vm["key-env"].as<std::string>(),
		.model = vm["model"].as<std::string>(),
		.context_size = vm["context-size"].as<std::uint64_t>(),
		.working_directory = working_directory,
		.verbose = vm.count("verbose") != 0,
		.max_turns = max_turns == vm.end() ? std::nullopt : std::make_optional(max_turns->second.as<std::uint64_t>()) };

	mla::agent agent(config);
	const auto prompt_option = vm.find("prompt");
	mla::console_ui ui(prompt_option != vm.end() ? stderr : stdout, config.verbose);

	if (prompt_option != vm.end())
	{
		const auto& prompt = prompt_option->second.as<std::string>();
		return run_prompt(agent, prompt == "-" ? read_stdin_prompt() : prompt, ui, prompt_output::final_message);
	}

	return run_repl(agent, ui);
}
catch (const std::exception& ex)
{
	mla::console_ui { }.show_error(ex.what());
	return EXIT_FAILURE;
}
