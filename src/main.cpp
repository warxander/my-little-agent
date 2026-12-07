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
#include <format>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <variant>

namespace po = boost::program_options;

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
		const auto format_tokens = [](auto tokens) { return tokens ? std::to_string(*tokens) : "?"; };
		const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(usage.elapsed);
		auto status = std::format("{:02}:{:02} minutes\t\t{} tokens processed", minutes.count(),
			(usage.elapsed - minutes).count(), format_tokens(usage.task_tokens));

		if (usage.task_cost && std::isfinite(*usage.task_cost))
			status += std::format("\t\t{:.8g} cost", *usage.task_cost);

		std::string percent = "?";
		if (usage.context_tokens)
			percent = std::format(
				"{:.0f}", 100.0 * static_cast<double>(*usage.context_tokens) / static_cast<double>(usage.context_size));

		return status
			+ std::format(
				"\t\t{}/{} total tokens ({}%)", format_tokens(usage.context_tokens), usage.context_size, percent);
	}

	std::string format_options(const mla::agent& agent)
	{
		const auto reasoning = agent.reasoning();
		const auto thinking = agent.thinking();
		std::string_view mode = "auto";
		if (thinking.has_value())
			mode = *thinking ? "on" : "off";

		return std::format("<model: {}> <reasoning: {}> <thinking: {}>", agent.model(),
			reasoning.empty() ? "default" : reasoning, mode);
	}

	void show_agent_event(mla::console_ui& ui, prompt_output output, mla::agent_event event)
	{
		using enum mla::agent_event_type;

		switch (event.type)
		{
			case message:
				if (output == prompt_output::all_messages)
					ui.show_message(event.text);
				break;

			case bash_command:
				ui.show_bash_command(event.text);
				break;

			case compaction:
				ui.show_status("Compacting context");
				break;

			case api_request:
				ui.show_status(std::format("API request:\n{}", event.text));
				break;

			case api_response:
				ui.show_status(std::format("API response:\n{}", event.text));
				break;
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
			ui.show_message(completion.final_message, false);

		ui.show_system(format_usage(completion.usage));
		return EXIT_SUCCESS;
	}

	void run_compact(mla::agent& agent, mla::console_ui& ui)
	{
		const task_interrupt interrupt;
		const auto result = agent.compact_history([&ui](mla::agent_event event)
		{ show_agent_event(ui, prompt_output::all_messages, event); }, interrupt.token());

		if (std::holds_alternative<mla::agent_interrupted>(result))
			ui.show_interrupted();
		else if (const auto* error = std::get_if<mla::agent_error>(&result))
			ui.show_error(error->message);
		else
			ui.show_system(std::get<bool>(result) ? "Context compacted" : "No history to compact");
	}

	bool run_repl_command(mla::agent& agent, const std::string& line, mla::console_ui& ui)
	{
		constexpr auto whitespace = " \t\r";

		const auto start = line.find_first_not_of(whitespace);
		if (start == std::string::npos || line[start] != '/')
			return false;

		const auto end = line.find_first_of(whitespace, start);
		if (std::string_view(line).substr(start, end - start) == "/once")
		{
			const auto prompt = line.find_first_not_of(whitespace, end);
			if (prompt == std::string::npos)
				ui.show_error("Usage: /once <prompt>");
			else
			{
				auto session = agent.temporary_session();
				run_prompt(session, std::string_view(line).substr(prompt), ui, prompt_output::all_messages);
			}

			return true;
		}

		const auto words = po::split_unix(line, whitespace, "", "");
		const auto& command = words.front();
		const std::string_view argument = words.size() == 2 ? words[1] : std::string_view {};

		if (command == "/model")
		{
			if (words.size() > 2)
				ui.show_error("Usage: /model [model]");
			else
				ui.show_system(std::format("Model set to {}", agent.set_model(argument)));
		}
		else if (command == "/reasoning")
		{
			if (argument.empty())
				ui.show_error("Usage: /reasoning <reasoning>");
			else
			{
				agent.set_reasoning(argument);
				ui.show_system(std::format("Reasoning effort set to {}", argument));
			}
		}
		else if (command == "/thinking")
		{
			if (argument == "auto")
				agent.set_thinking(std::nullopt);
			else if (argument == "on" || argument == "off")
				agent.set_thinking(argument == "on");
			else
			{
				ui.show_error("Usage: /thinking <auto|on|off>");
				return true;
			}

			ui.show_system(std::format("Thinking set to {}", argument));
		}
		else if (command == "/clear" || command == "/compact" || command == "/options" || command == "/status")
		{
			if (words.size() != 1)
				ui.show_error("Usage: " + command);
			else if (command == "/clear")
			{
				agent.clear_history();
				ui.show_system("History cleared");
			}
			else if (command == "/compact")
				run_compact(agent, ui);
			else if (command == "/options")
				ui.show_system(format_options(agent));
			else if (const auto& usage = agent.previous_usage())
				ui.show_system(format_usage(*usage));
			else
				ui.show_system("No previous usage");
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
	po::options_description desc("Options");
	mla::agent_config config;

	auto options = desc.add_options();
	options("help,h", "Show help");
	options("model,m", po::value(&config.model)->required(), "Model");
	options("context-size,c", po::value(&config.context_size)->required(), "Context size");
	options("max-turns", po::value<std::uint64_t>(), "Maximum turns per task");
	options("base-url,b", po::value<std::string>()->default_value("http://127.0.0.1:8000/v1"), "API base URL");
	options(
		"key-env,k", po::value(&config.api_key_env)->default_value("OPENAI_API_KEY"), "API key environment variable");
	options("cwd", po::value(&config.working_directory)->default_value(std::filesystem::current_path()),
		"Working Directory");
	options("prompt,p", po::value<std::string>(), "Single prompt");
	options("verbose,v", "Dump API requests/responses and full status messages");

	po::variables_map vm;
	po::store(po::parse_command_line(argc, argv, desc), vm);

	if (vm.count("help"))
	{
		std::cout << desc;
		return EXIT_SUCCESS;
	}

	po::notify(vm);

	if (!std::filesystem::is_directory(config.working_directory))
		throw std::runtime_error("--cwd doesn't exist or is not a directory");

	const auto base_url = boost::urls::parse_uri(vm["base-url"].as<std::string>());
	if (!base_url)
		throw std::runtime_error("Invalid --base-url (expected an absolute HTTP or HTTPS URL)");

	config.api_base_url = *base_url;
	config.verbose = vm.count("verbose") != 0;
	if (vm.count("max-turns"))
		config.max_turns = vm["max-turns"].as<std::uint64_t>();

	mla::agent agent(config);
	const auto prompt = vm.find("prompt");
	mla::console_ui ui(prompt == vm.end() ? stdout : stderr, config.verbose);
	if (prompt == vm.end())
		return run_repl(agent, ui);

	const auto& text = prompt->second.as<std::string>();
	if (text == "-")
		return run_prompt(agent, read_stdin_prompt(), ui, prompt_output::final_message);

	return run_prompt(agent, text, ui, prompt_output::final_message);
}
catch (const std::exception& ex)
{
	mla::console_ui {}.show_error(ex.what());
	return EXIT_FAILURE;
}
