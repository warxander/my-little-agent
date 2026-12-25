#ifndef MLA_API_CLIENT_HPP
#define MLA_API_CLIENT_HPP

#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/json/fwd.hpp>
#include <boost/url/url.hpp>

#include <future>
#include <optional>
#include <stop_token>
#include <string>

namespace mla
{
	class api_client
	{
	public:
		using response_type = boost::beast::http::response<boost::beast::http::string_body>;

		api_client(const boost::urls::url& base_url, const std::string& api_key);

		void clear_payload() noexcept { std::string {}.swap(_request.body()); }
		response_type post(const boost::json::object& payload, const std::stop_token& stop);

	private:
		using endpoints_type = boost::asio::ip::tcp::resolver::results_type;
		using request_type = boost::beast::http::request<boost::beast::http::string_body>;

		endpoints_type resolve(const std::stop_token& stop);

		template <class Stream>
		boost::asio::awaitable<response_type> send_request(
			Stream& stream, const endpoints_type& endpoints, std::stop_token stop) const;

		const std::string _host;
		const std::string _port;
		const bool _use_sni;
		request_type _request;

		std::optional<boost::asio::ssl::context> _ssl_context;
		std::future<endpoints_type> _pending_resolution;
	};
}

#endif
