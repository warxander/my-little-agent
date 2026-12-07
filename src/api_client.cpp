#include <mla/api_client.hpp>

#include <mla/interruption.hpp>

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
#include <boost/json/serialize.hpp>
#include <boost/url/host_type.hpp>
#include <boost/url/scheme.hpp>

#include <openssl/err.h>
#include <openssl/tls1.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

namespace
{
	constexpr auto ConnectTimeout = std::chrono::seconds(15);
	constexpr auto RequestTimeout = std::chrono::seconds(180);
	constexpr auto ResolvePollInterval = std::chrono::milliseconds(50);
}

namespace mla
{
	api_client::api_client(const boost::urls::url& base_url, const std::string& key_env)
		: _base_url_host(base_url.host_address())
		, _base_url_port(base_url.port())
		, _use_sni(base_url.host_type() == boost::urls::host_type::name)
		, _host_header(base_url.port().empty() ? base_url.encoded_host() : base_url.encoded_host_and_port())
	{
		if (_base_url_host.empty())
			throw std::runtime_error("API base URL requires a host");

		const auto scheme = base_url.scheme_id();
		const bool use_tls = scheme == boost::urls::scheme::https;

		if (!use_tls && scheme != boost::urls::scheme::http)
			throw std::runtime_error("Only HTTP and HTTPS are supported");

		if (_base_url_port.empty())
			_base_url_port = use_tls ? "443" : "80";

		if (const auto* key = std::getenv(key_env.c_str()); key && *key)
			_authorization = "Bearer " + std::string(key);

		auto target_url = base_url;
		std::string path(target_url.encoded_path());
		if (!path.ends_with('/'))
			path += '/';
		path += "responses";
		target_url.set_encoded_path(path);
		_post_target = target_url.encoded_target();

		if (use_tls)
		{
			_ssl_context.emplace(boost::asio::ssl::context::tls_client);
			_ssl_context->set_default_verify_paths();
			_ssl_context->set_verify_mode(boost::asio::ssl::verify_peer);
		}
	}

	api_client::response_type api_client::post(
		const boost::json::object& payload, const request_handler& on_request, std::stop_token stop)
	{
		throw_if_interrupted(stop);
		request_type request(boost::beast::http::verb::post, _post_target, 11);

		request.keep_alive(false);
		request.set(boost::beast::http::field::host, _host_header);
		request.set(boost::beast::http::field::content_type, "application/json");
		request.set(boost::beast::http::field::user_agent, BOOST_BEAST_VERSION_STRING);

		if (_authorization)
			request.set(boost::beast::http::field::authorization, *_authorization);

		request.body() = boost::json::serialize(payload);
		if (on_request)
			on_request(request.body());
		request.prepare_payload();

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
				= boost::asio::co_spawn(ioc, exchange(stream, request, endpoints, stop), boost::asio::use_future);
			ioc.run();

			throw_if_interrupted(stop);

			return response_future.get();
		};

		if (_ssl_context)
			return send(boost::asio::ssl::stream<boost::beast::tcp_stream>(ioc, *_ssl_context));

		return send(boost::beast::tcp_stream(ioc));
	}

	api_client::resolver_results api_client::resolve(std::stop_token stop)
	{
		throw_if_interrupted(stop);
		if (!_pending_resolve.valid())
		{
			std::packaged_task<resolver_results()> lookup([host = _base_url_host, port = _base_url_port]
			{
				boost::asio::io_context ioc;
				boost::asio::ip::tcp::resolver resolver(ioc);
				boost::beast::error_code ec;

				auto endpoints = resolver.resolve(host, port, ec);
				if (ec)
					throw boost::beast::system_error(ec, "DNS lookup");

				return endpoints;
			});

			auto pending = lookup.get_future();
			std::thread(std::move(lookup)).detach();
			_pending_resolve = std::move(pending);
		}

		const auto deadline = std::chrono::steady_clock::now() + ConnectTimeout;
		while (_pending_resolve.wait_until(std::min(deadline, std::chrono::steady_clock::now() + ResolvePollInterval))
			!= std::future_status::ready)
		{
			throw_if_interrupted(stop);

			if (std::chrono::steady_clock::now() >= deadline)
				throw boost::beast::system_error(boost::beast::error::timeout, "DNS lookup");
		}

		throw_if_interrupted(stop);
		return _pending_resolve.get();
	}

	template <class Stream>
	boost::asio::awaitable<api_client::response_type> api_client::exchange(
		Stream& stream, const request_type& request, const resolver_results& endpoints, std::stop_token stop) const
	{
		throw_if_interrupted(stop);
		auto& transport = boost::beast::get_lowest_layer(stream);
		transport.expires_after(ConnectTimeout);

		boost::beast::error_code ec;
		auto completion = boost::asio::redirect_error(boost::asio::use_awaitable, ec);

		co_await transport.async_connect(endpoints, completion);
		if (ec)
			throw boost::beast::system_error(ec, "API connection");

		if constexpr (std::is_same_v<Stream, boost::asio::ssl::stream<boost::beast::tcp_stream>>)
		{
			if (_use_sni && !SSL_set_tlsext_host_name(stream.native_handle(), _base_url_host.c_str()))
			{
				const auto ssl_err = static_cast<int>(::ERR_get_error());
				throw boost::beast::system_error(ssl_err
						? boost::beast::error_code(ssl_err, boost::asio::error::get_ssl_category())
						: boost::asio::error::invalid_argument,
					"SNI setup");
			}

			stream.set_verify_callback(boost::asio::ssl::host_name_verification(_base_url_host));

			co_await stream.async_handshake(boost::asio::ssl::stream_base::client, completion);
			if (ec)
				throw boost::beast::system_error(ec, "TLS handshake");
		}

		transport.expires_after(RequestTimeout);

		co_await boost::beast::http::async_write(stream, request, completion);
		if (ec)
			throw boost::beast::system_error(ec, "API request write");

		boost::beast::flat_buffer buffer;
		while (true)
		{
			response_type response;

			co_await boost::beast::http::async_read(stream, buffer, response, completion);
			if (ec)
				throw boost::beast::system_error(ec, "API response read");

			if (response.result() == boost::beast::http::status::switching_protocols)
				throw std::runtime_error("Unexpected API protocol upgrade");

			if (response.result_int() / 100 != 1)
				co_return response;
		}
	}
}
