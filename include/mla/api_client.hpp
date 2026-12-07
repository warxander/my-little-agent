#ifndef MLA_API_CLIENT_HPP
#define MLA_API_CLIENT_HPP

#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/json/fwd.hpp>
#include <boost/url/url.hpp>

#include <functional>
#include <future>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace mla
{
	class api_client
	{
		using resolver_results = boost::asio::ip::tcp::resolver::results_type;
		using request_type = boost::beast::http::request<boost::beast::http::string_body>;
		using response_type = boost::beast::http::response<boost::beast::http::string_body>;

		const std::string _base_url_host;
		std::string _base_url_port;
		const bool _use_sni;
		const std::string _host_header;
		std::optional<std::string> _authorization;
		std::string _post_target;

		std::optional<boost::asio::ssl::context> _ssl_context;
		std::future<resolver_results> _pending_resolve;

	public:
		using request_handler = std::function<void(std::string_view)>;

		api_client(const boost::urls::url& base_url, const std::string& key_env);

		response_type post(
			const boost::json::object& payload, const request_handler& on_request = { }, std::stop_token stop = { });

	private:
		resolver_results resolve(std::stop_token stop);

		template <class Stream>
		boost::asio::awaitable<response_type> exchange(
			Stream& stream, const request_type& request, const resolver_results& endpoints, std::stop_token stop) const;
	};
}

#endif
