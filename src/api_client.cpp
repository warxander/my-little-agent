#include "api_client.hpp"

#include <mla/interruption.hpp>

#include "json.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/beast/version.hpp>
#include <boost/json/object.hpp>
#include <boost/url/host_type.hpp>
#include <boost/url/scheme.hpp>

#include <openssl/err.h>
#include <openssl/tls1.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

namespace
{
	constexpr auto ConnectTimeout = std::chrono::seconds(15);
	constexpr auto RequestTimeout = std::chrono::seconds(180);
	constexpr auto ResolvePollInterval = std::chrono::milliseconds(50);

	std::string server_port(const boost::urls::url& url)
	{
		if (!url.port().empty())
			return std::string(url.port());

		return url.scheme_id() == boost::urls::scheme::https ? "443" : "80";
	}
}

namespace mla
{
	api_client::api_client(const boost::urls::url& base_url, const std::string& api_key)
		: _host(base_url.host_address())
		, _port(server_port(base_url))
		, _use_sni(base_url.host_type() == boost::urls::host_type::name)
		, _request(boost::beast::http::verb::post, "/", 11)
	{
		if (_host.empty())
			throw std::invalid_argument("API base URL requires a host");

		const auto scheme = base_url.scheme_id();
		const bool use_tls = scheme == boost::urls::scheme::https;

		if (!use_tls && scheme != boost::urls::scheme::http)
			throw std::invalid_argument("Only HTTP and HTTPS are supported");

		auto target_url = base_url;
		std::string path(target_url.encoded_path());

		if (!path.ends_with('/'))
			path += '/';

		path += "responses";
		target_url.set_encoded_path(path);
		_request.target(target_url.encoded_target());
		_request.keep_alive(false);
		_request.set(boost::beast::http::field::host,
			base_url.port().empty() ? base_url.encoded_host() : base_url.encoded_host_and_port());
		_request.set(boost::beast::http::field::content_type, "application/json");
		_request.set(boost::beast::http::field::user_agent, BOOST_BEAST_VERSION_STRING);

		if (!api_key.empty())
			_request.set(boost::beast::http::field::authorization, "Bearer " + api_key);

		if (use_tls)
		{
			_ssl_context.emplace(boost::asio::ssl::context::tls_client);
			_ssl_context->set_default_verify_paths();
			_ssl_context->set_verify_mode(boost::asio::ssl::verify_peer);
		}
	}

	api_client::response_type api_client::post(const boost::json::object& payload, const std::stop_token& stop)
	{
		throw_if_interrupted(stop);
		auto& body = _request.body();
		body.clear();
		serialize_chunks(payload, [&](std::string_view chunk) { body.append(chunk); });
		_request.prepare_payload();

		const auto endpoints = resolve(stop);

		boost::asio::io_context ioc;
		const auto send = [&](auto stream)
		{
			const std::stop_callback cancel_request(stop, [&ioc, &stream]
			{
				boost::asio::post(ioc, [&stream]
				{
					boost::beast::error_code ignored;
					boost::beast::get_lowest_layer(stream).socket().close(ignored);
				});
			});

			auto response_future
				= boost::asio::co_spawn(ioc, send_request(stream, endpoints, stop), boost::asio::use_future);
			ioc.run();

			throw_if_interrupted(stop);

			return response_future.get();
		};

		if (_ssl_context)
			return send(boost::asio::ssl::stream<boost::beast::tcp_stream>(ioc, *_ssl_context));

		return send(boost::beast::tcp_stream(ioc));
	}

	api_client::endpoints_type api_client::resolve(const std::stop_token& stop)
	{
		throw_if_interrupted(stop);

		if (!_pending_resolution.valid())
		{
			std::packaged_task<endpoints_type()> lookup([host = _host, port = _port]
			{
				boost::asio::io_context ioc;
				boost::asio::ip::tcp::resolver resolver(ioc);
				boost::beast::error_code ec;

				const auto endpoints = resolver.resolve(host, port, ec);

				if (ec)
					throw boost::beast::system_error(ec, "DNS lookup");

				return endpoints;
			});

			auto resolution_future = lookup.get_future();
			std::thread(std::move(lookup)).detach();
			_pending_resolution = std::move(resolution_future);
		}

		const auto deadline = std::chrono::steady_clock::now() + ConnectTimeout;

		while (
			_pending_resolution.wait_until(std::min(deadline, std::chrono::steady_clock::now() + ResolvePollInterval))
			!= std::future_status::ready)
		{
			throw_if_interrupted(stop);

			if (std::chrono::steady_clock::now() >= deadline)
				throw boost::beast::system_error(boost::beast::error::timeout, "DNS lookup");
		}

		throw_if_interrupted(stop);
		return _pending_resolution.get();
	}

	template <class Stream>
	boost::asio::awaitable<api_client::response_type> api_client::send_request(
		Stream& stream, const endpoints_type& endpoints, std::stop_token stop) const
	{
		throw_if_interrupted(stop);
		auto& transport = boost::beast::get_lowest_layer(stream);
		transport.expires_after(ConnectTimeout);

		boost::beast::error_code ec;
		const auto completion = boost::asio::redirect_error(boost::asio::use_awaitable, ec);

		const auto check_error = [&ec](const char* operation)
		{
			if (ec)
				throw boost::beast::system_error(ec, operation);
		};

		co_await transport.async_connect(endpoints, completion);
		check_error("API connection");

		if constexpr (std::is_same_v<Stream, boost::asio::ssl::stream<boost::beast::tcp_stream>>)
		{
			if (_use_sni && !SSL_set_tlsext_host_name(stream.native_handle(), _host.c_str()))
			{
				const auto ssl_error = static_cast<int>(::ERR_get_error());
				throw boost::beast::system_error(ssl_error
						? boost::beast::error_code(ssl_error, boost::asio::error::get_ssl_category())
						: boost::asio::error::invalid_argument,
					"SNI setup");
			}

			stream.set_verify_callback(boost::asio::ssl::host_name_verification(_host));

			co_await stream.async_handshake(boost::asio::ssl::stream_base::client, completion);
			check_error("TLS handshake");
		}

		transport.expires_after(RequestTimeout);

		co_await boost::beast::http::async_write(stream, _request, completion);
		check_error("API request write");

		boost::beast::flat_buffer buffer;

		while (true)
		{
			response_type response;

			co_await boost::beast::http::async_read(stream, buffer, response, completion);
			check_error("API response read");

			if (response.result() == boost::beast::http::status::switching_protocols)
				throw std::runtime_error("Unexpected API protocol upgrade");

			if (response.result_int() / 100 != 1)
				co_return response;
		}
	}
}
