#include <mla/agent.hpp>

#include "console_ui.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/program_options/options_description.hpp>
#include <boost/program_options/parsers.hpp>
#include <boost/program_options/value_semantic.hpp>
#include <boost/program_options/variables_map.hpp>
#include <boost/url/parse.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include <pwd.h>
#include <unistd.h>

namespace po = boost::program_options;

namespace
{
	using ConfigOption = std::pair<boost::json::string_view, const char*>;
	constexpr ConfigOption ConfigOptions[] {
		{ "model", "model" },
		{ "baseUrl", "base-url" },
		{ "apiKey", "api-key" },
		{ "contextSize", "context-size" },
		{ "maxTurns", "max-turns" },
		{ "bashTimeout", "bash-timeout" },
		{ "reserveTokens", "reserve-tokens" },
		{ "temperature", "temp" },
		{ "topP", "top-p" },
		{ "topK", "top-k" },
		{ "minP", "min-p" },
		{ "seed", "seed" },
		{ "repetitionPenalty", "repetition-penalty" },
		{ "presencePenalty", "presence-penalty" },
		{ "frequencyPenalty", "frequency-penalty" },
		{ "maxOutputTokens", "max-output-tokens" },
		{ "reasoning", "reasoning" },
		{ "thinking", "thinking" },
		{ "thinkingBudget", "thinking-budget" },
	};

	constexpr std::string_view ReplHelp = R"(/help                  Show this help
/status                Show session settings and last task usage
/model [name]          Show or change the model
/reasoning [effort]    Show or set auto, low, medium, high or xhigh
/thinking [mode]       Show or set auto, on or off
/once <prompt>         Run a prompt with a separate history
/clear                 Clear conversation history
/compact               Summarize earlier work
/exit, /quit           Exit the agent

Ctrl+C                 Interrupt the current task
Ctrl+D                 Exit at an empty prompt)";

	class interrupt_handler
	{
	public:
		interrupt_handler()
		{
			_signals.async_wait([this](boost::system::error_code ec, int)
			{
				if (!ec)
					_stop.request_stop();
			});
			_thread = std::jthread([this] { _io.run(); });
		}

		~interrupt_handler() { _io.stop(); }

		std::stop_token token() const noexcept { return _stop.get_token(); }

	private:
		const std::stop_source _stop;
		boost::asio::io_context _io;
		boost::asio::signal_set _signals { _io, SIGINT };
		std::jthread _thread;
	};

	std::string read_stdin_prompt()
	{
		std::string prompt;
		std::array<char, BUFSIZ> buffer;

		while (const auto bytes_read = std::fread(buffer.data(), 1, buffer.size(), stdin))
			prompt.append(buffer.data(), bytes_read);

		if (std::ferror(stdin))
			throw std::runtime_error("Could not read prompt from stdin");

		return prompt;
	}

	std::filesystem::path default_config_path()
	{
		if (const auto* home = std::getenv("HOME"); home && *home)
			return std::filesystem::path(home) / ".my-little-agent/settings.json";

		if (const auto* user = ::getpwuid(::getuid()); user && user->pw_dir && *user->pw_dir)
			return std::filesystem::path(user->pw_dir) / ".my-little-agent/settings.json";

		return {};
	}

	void load_config(const po::options_description& options, po::variables_map& option_values)
	{
		const auto config_option = option_values.find("config");
		const bool has_explicit_path = config_option != option_values.end();

		const auto path = has_explicit_path ? std::filesystem::path(config_option->second.as<std::string>())
											: default_config_path();

		if (!has_explicit_path && path.empty())
			return;

		const auto status = std::filesystem::status(path);

		if (!has_explicit_path && !std::filesystem::exists(status))
			return;

		if (!std::filesystem::is_regular_file(status))
			throw std::runtime_error("Could not read config file: " + path.native());

		std::ifstream file(path);

		if (!file)
			throw std::runtime_error("Could not read config file: " + path.native());

		boost::system::error_code ec;

		const auto settings = boost::json::parse(file, ec);

		if (file.bad())
			throw std::runtime_error("Could not read config file: " + path.native());

		if (ec)
			throw std::runtime_error("Could not parse config file " + path.native() + ": " + ec.message());

		if (!settings.is_object())
			throw std::runtime_error("Config file must contain a JSON object: " + path.native());

		po::parsed_options config_options(&options);

		for (const auto& setting : settings.as_object())
		{
			const auto option = std::ranges::find(ConfigOptions, setting.key(), &ConfigOption::first);

			if (option == std::end(ConfigOptions))
			{
				std::cerr << "Skip unsupported \"" << boost::json::serialize(setting.key()) << "\" config option\n";
				continue;
			}

			const std::string name(option->second);
			const auto existing_option = option_values.find(name);

			if (existing_option != option_values.end() && !existing_option->second.defaulted())
				continue;

			const auto& value = setting.value();

			if (value.is_null())
				continue;

			if (value.is_array() || value.is_object())
				throw std::runtime_error("Config option must be a scalar value: " + std::string(setting.key()));

			auto& entry = config_options.options.emplace_back();
			entry.string_key = name;
			entry.value.push_back(
				value.is_string() ? std::string(value.as_string().subview()) : boost::json::serialize(value));
		}

		po::store(config_options, option_values);
	}

	template <class T = std::uint64_t> T parse_limit(const po::variables_map& option_values, const std::string& name)
	{
		const auto& text = option_values[name].as<std::string>();
		T value = 0;
		const auto* end = text.data() + text.size();
		const auto [parsed_end, error] = std::from_chars(text.data(), end, value);

		if (error != std::errc {} || parsed_end != end)
			throw std::runtime_error("--" + name + " must be a non-negative integer");

		return value;
	}

	bool valid_reasoning_effort(std::string_view effort)
	{
		return effort == "auto" || effort == "low" || effort == "medium" || effort == "high" || effort == "xhigh";
	}

	std::optional<bool> parse_thinking(std::string_view mode)
	{
		if (mode == "auto")
			return std::nullopt;

		if (mode == "on" || mode == "true")
			return true;

		if (mode == "off" || mode == "false")
			return false;

		throw std::invalid_argument("--thinking must be auto, on or off");
	}

	std::string format_tokens(std::optional<std::uint64_t> tokens) { return tokens ? std::to_string(*tokens) : "?"; }

	std::string percent(std::uint64_t count, std::uint64_t total)
	{
		return std::format("{:.0f}%", 100.0 * static_cast<double>(count) / static_cast<double>(total));
	}

	std::string format_usage(const mla::agent_usage& usage, bool detailed)
	{
		const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(usage.elapsed);
		const auto elapsed_time = std::format("{:02}:{:02}", minutes.count(), (usage.elapsed - minutes).count());
		const auto format_context = [&](std::optional<std::uint64_t> tokens)
		{
			auto text = std::format("{}/{}", format_tokens(tokens), usage.context_size);

			if (tokens)
				text += std::format(" ({})", percent(*tokens, usage.context_size));

			return text;
		};

		std::optional<std::uint64_t> uncached_tokens;
		std::string cache_hit_rate;

		if (usage.input_tokens && usage.cached_tokens)
		{
			uncached_tokens = *usage.input_tokens - *usage.cached_tokens;

			if (*usage.input_tokens != 0)
				cache_hit_rate = percent(*usage.cached_tokens, *usage.input_tokens);
		}

		std::string status;

		if (detailed)
		{
			status = std::format(
				"Time         {}\nRequests     {}\n"
				"Input        {}\nOutput       {}\nCached       {}{}\nUncached     {}\nTotal        {}\n"
				"Context      {}\nPeak         {}\nCompactions  {}\nSummaries    {}",
				elapsed_time, usage.requests, format_tokens(usage.input_tokens), format_tokens(usage.output_tokens),
				format_tokens(usage.cached_tokens), cache_hit_rate.empty() ? "" : " (" + cache_hit_rate + ")",
				format_tokens(uncached_tokens), format_tokens(usage.total_tokens), format_context(usage.context_tokens),
				format_context(usage.peak_context_tokens), usage.compactions, usage.summaries);
		}
		else
		{
			status = std::format("{}  {} request{}  {} tokens  {} cached  context {}", elapsed_time, usage.requests,
				usage.requests == 1 ? "" : "s", format_tokens(usage.total_tokens),
				cache_hit_rate.empty() ? "?" : cache_hit_rate, format_context(usage.context_tokens));
		}

		if (usage.cost && std::isfinite(*usage.cost))
			status += detailed ? std::format("\nCost         {:.8g}", *usage.cost)
							   : std::format("  {:.8g} cost", *usage.cost);

		return status;
	}

	std::string_view reasoning_mode(const mla::agent& agent)
	{
		return agent.reasoning_effort().empty() ? "auto" : agent.reasoning_effort();
	}

	std::string_view thinking_mode(const mla::agent& agent)
	{
		const auto thinking = agent.thinking();
		return !thinking ? "auto" : *thinking ? "on" : "off";
	}

	void show_session_status(const mla::agent& agent, const mla::agent_config& config, mla::console_ui& ui)
	{
		auto text = std::format("Model        {}\nReasoning    {}\nThinking     {}\nDirectory    {}\n", agent.model(),
			reasoning_mode(agent), thinking_mode(agent), config.working_directory.native());

		text += std::format(
			"Bash timeout {}\n", config.bash_timeout ? std::format("{}s", config.bash_timeout) : "unlimited");

		if (config.approve_bash)
			text += "Bash approval required for every command\n";

		const auto show_option = [&text](std::string_view label, const auto& value)
		{
			if (value)
				text += std::format("{:<13}{}\n", label, *value);
		};

		show_option("Temperature", config.temperature);
		show_option("Top P", config.top_p);
		show_option("Top K", config.top_k);
		show_option("Min P", config.min_p);
		show_option("Seed", config.seed);
		show_option("Repetition", config.repetition_penalty);
		show_option("Presence", config.presence_penalty);
		show_option("Frequency", config.frequency_penalty);
		show_option("Max output", config.max_output_tokens);
		show_option("Think budget", config.thinking_budget);

		if (const auto& usage = agent.last_usage())
			text += "\n" + format_usage(*usage, true);
		else
			text += std::format("Context size {} tokens\n\nNo previous usage", config.context_size);

		ui.show_system(text);
	}

	void run_prompt(mla::agent& agent, std::string_view prompt, mla::console_ui& ui)
	{
		const interrupt_handler interrupt;
		const auto answer = agent.run(prompt, std::ref(ui), interrupt.token());

		if (!ui.is_repl())
			ui.show_message(answer);

		ui.show_system(format_usage(*agent.last_usage(), false));
	}

	bool run_repl_line(mla::agent& agent, const mla::agent_config& config, std::string_view line, mla::console_ui& ui)
	{
		constexpr auto Whitespace = " \t\r";
		const auto command_start = line.find_first_not_of(Whitespace);

		if (command_start == std::string_view::npos)
			return true;

		const auto command_end = line.find_first_of(Whitespace, command_start);
		const auto command = line.substr(command_start, command_end - command_start);

		if (!command.starts_with('/') || command.find_first_of("/.", 1) != std::string_view::npos)
		{
			run_prompt(agent, line, ui);
			return true;
		}

		const auto argument_start = line.find_first_not_of(Whitespace, command_end);
		const auto argument = argument_start == std::string_view::npos
			? std::string_view {}
			: line.substr(argument_start, line.find_last_not_of(Whitespace) - argument_start + 1);

		if (command == "/once")
		{
			if (argument.empty())
				throw std::invalid_argument("Usage: /once <prompt>");

			auto session = agent.make_temporary_session();
			run_prompt(session, line.substr(argument_start), ui);
		}
		else if (command == "/model")
		{
			if (argument.find_first_of(Whitespace) != std::string_view::npos)
				throw std::invalid_argument("Usage: /model [name]");

			if (!argument.empty())
				agent.set_model(argument);

			ui.show_system(std::format("Model: {}", agent.model()));
		}
		else if (command == "/reasoning")
		{
			if (!argument.empty())
			{
				if (!valid_reasoning_effort(argument))
					throw std::invalid_argument("Usage: /reasoning [auto|low|medium|high|xhigh]");

				agent.set_reasoning_effort(argument);
			}

			ui.show_system(std::format("Reasoning: {}", reasoning_mode(agent)));
		}
		else if (command == "/thinking")
		{
			if (argument == "auto")
				agent.set_thinking(std::nullopt);
			else if (argument == "on" || argument == "off")
				agent.set_thinking(argument == "on");
			else if (!argument.empty())
				throw std::invalid_argument("Usage: /thinking [auto|on|off]");

			ui.show_system(std::format("Thinking: {}", thinking_mode(agent)));
		}
		else if (command == "/clear" || command == "/compact" || command == "/status" || command == "/help"
			|| command == "/exit" || command == "/quit")
		{
			if (!argument.empty())
				throw std::invalid_argument(std::format("Usage: {}", command));

			if (command == "/exit" || command == "/quit")
				return false;

			if (command == "/help")
				ui.show_system(ReplHelp);
			else if (command == "/status")
				show_session_status(agent, config, ui);
			else if (command == "/clear")
			{
				agent.clear_history();
				ui.show_system("History cleared");
			}
			else
			{
				const interrupt_handler interrupt;
				const bool compacted = agent.compact_history(std::ref(ui), interrupt.token());
				ui.show_system(compacted ? "History compacted" : "No history to compact");
			}
		}
		else
		{
			std::error_code ec;

			if (!std::filesystem::exists(command, ec))
				throw std::invalid_argument(
					std::format("Unknown command '{}'. Use /help for available commands.", command));

			run_prompt(agent, line, ui);
		}

		return true;
	}

	void run_repl(mla::agent& agent, const mla::agent_config& config, mla::console_ui& ui)
	{
		const bool is_interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);

		if (is_interactive)
			ui.show_system(std::format(
				"{}    {} tokens\n{}\n", agent.model(), config.context_size, config.working_directory.native()));

		std::string prompt;

		while (true)
		{
			if (is_interactive)
				std::cout << ":> " << std::flush;

			if (!std::getline(std::cin, prompt))
				break;

			try
			{
				if (!run_repl_line(agent, config, prompt, ui))
					return;
			}
			catch (const mla::agent_interrupted& ex)
			{
				ui.show_system(ex.what());
			}
			catch (const std::exception& ex)
			{
				ui.show_error(ex.what());
			}
		}

		if (std::ferror(stdin) || std::cin.bad() || !std::cin.eof())
			throw std::runtime_error("Could not read prompt");
	}
}

int main(int argc, char* argv[])
try
{
	po::options_description options("Options");
	mla::agent_config config;

	auto add_option = options.add_options();
	add_option("help,h", "Show help");
	add_option("config", po::value<std::string>(), "Config file");
	add_option("model,m", po::value(&config.model)->required(), "Model");
	add_option("context-size,c", po::value<std::string>()->required(), "Context size");
	add_option("max-turns", po::value<std::string>(), "Maximum turns per task");
	add_option("bash-timeout", po::value<std::string>(), "Maximum seconds per Bash command");
	add_option("manual-approval,a", "Ask for approval before each Bash call");
	add_option("reserve-tokens", po::value<std::string>(), "Tokens reserved for auto-compaction");
	add_option("base-url,b", po::value<std::string>()->default_value("http://127.0.0.1:8000/v1"), "API base URL");
	add_option("api-key,k", po::value(&config.api_key), "API key");
	add_option(
		"cwd", po::value<std::string>()->default_value(std::filesystem::current_path().native()), "Working Directory");
	add_option("prompt,p", po::value<std::string>(), "Single prompt");

	const auto number = []<class T>(std::optional<T>& target)
	{ return po::value<T>()->notifier([&target](T value) { target = value; }); };

	add_option("temp,t", number(config.temperature), "Sampling temperature");
	add_option("top-p", number(config.top_p), "Nucleus sampling threshold");
	add_option("top-k", number(config.top_k), "Top K tokens");
	add_option("min-p", number(config.min_p), "Relative probability threshold");
	add_option("seed", number(config.seed), "Sampling seed");
	add_option("repetition-penalty", number(config.repetition_penalty), "Repetition penalty");
	add_option("presence-penalty", number(config.presence_penalty), "Presence penalty");
	add_option("frequency-penalty", number(config.frequency_penalty), "Frequency penalty");
	add_option("max-output-tokens", po::value<std::string>(), "Maximum output tokens per request");
	add_option("reasoning", po::value(&config.reasoning_effort), "Reasoning effort");
	add_option("thinking", po::value<std::string>(), "Thinking mode");
	add_option("thinking-budget", po::value<std::string>(), "Thinking token budget");

	po::variables_map option_values;
	po::store(po::parse_command_line(argc, argv, options), option_values);

	if (option_values.count("help"))
	{
		std::cout << options;
		return EXIT_SUCCESS;
	}

	load_config(options, option_values);
	po::notify(option_values);

	config.working_directory = std::filesystem::absolute(option_values["cwd"].as<std::string>());

	if (!std::filesystem::is_directory(config.working_directory))
		throw std::runtime_error("--cwd doesn't exist or is not a directory");

	const auto base_url = boost::urls::parse_uri(option_values["base-url"].as<std::string>());

	if (!base_url)
		throw std::runtime_error("Invalid --base-url (expected an absolute HTTP or HTTPS URL)");

	config.api_base_url = *base_url;
	config.context_size = parse_limit(option_values, "context-size");

	if (option_values.count("reserve-tokens"))
		config.reserve_tokens = parse_limit(option_values, "reserve-tokens");

	if (option_values.count("max-turns"))
		config.max_turns = parse_limit(option_values, "max-turns");

	if (option_values.count("bash-timeout"))
		config.bash_timeout = parse_limit<std::uint32_t>(option_values, "bash-timeout");

	if (option_values.count("max-output-tokens"))
		config.max_output_tokens = parse_limit(option_values, "max-output-tokens");

	if (option_values.count("thinking-budget"))
		config.thinking_budget = parse_limit(option_values, "thinking-budget");

	if (option_values.count("reasoning") && !valid_reasoning_effort(config.reasoning_effort))
		throw std::invalid_argument("--reasoning must be auto, low, medium, high or xhigh");

	if (option_values.count("thinking"))
		config.thinking = parse_thinking(option_values["thinking"].as<std::string>());

	const auto prompt_option = option_values.find("prompt");
	const bool manual_approval = option_values.count("manual-approval") != 0;
	mla::console_ui ui(prompt_option == option_values.end(), manual_approval);

	if (manual_approval)
		config.approve_bash = std::bind_front(&mla::console_ui::approve_bash, &ui);

	mla::agent agent(config);

	if (manual_approval)
		ui.show_system("Each Bash call requires your approval. Commands run with your permissions.");

	if (ui.is_repl())
		run_repl(agent, config, ui);
	else
	{
		const auto& prompt = prompt_option->second.as<std::string>();

		if (prompt == "-")
			run_prompt(agent, read_stdin_prompt(), ui);
		else
			run_prompt(agent, prompt, ui);
	}

	return EXIT_SUCCESS;
}
catch (const mla::agent_interrupted& ex)
{
	mla::console_ui {}.show_system(ex.what());
	return 128 + SIGINT;
}
catch (const std::exception& ex)
{
	mla::console_ui {}.show_error(ex.what());
	return EXIT_FAILURE;
}
