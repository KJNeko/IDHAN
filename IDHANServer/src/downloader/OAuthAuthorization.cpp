#include "ServerDownloadSessions.hpp"

#include <ada.h>
#include <folly/ScopeGuard.h>
#include <folly/coro/Timeout.h>
#include <folly/coro/WithCancellation.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <ranges>
#include <set>
#include <span>
#include <utility>

#include "Config.hpp"
#include "DownloadProgress.hpp"
#include "db/downloaderSecrets.hpp"
#include "idhan/downloader/HttpUrl.hpp"
#include "idhan/downloader/OAuthCodeFlow.hpp"
#include "idhan/downloader/bindings/fetch/BufferedResponse.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
#include "logging/log.hpp"

namespace idhan::downloader
{

static std::string credential( const Json::Value& values, const char* key )
{
	const auto& value { values[ key ] };
	return value.isString() ? value.asString() : std::string {};
}

static OAuthClient oauthClient( const ParserOAuth& config, const Json::Value& credentials )
{
	auto id { credential( credentials, "client_id" ) };
	auto secret { credential( credentials, "client_secret" ) };
	if ( isBlank( id ) ) id = config.default_client_id;
	if ( isBlank( secret ) && id == config.default_client_id ) secret = config.default_client_secret;
	return { std::move( id ), std::move( secret ) };
}

static std::string timestampHash( const std::string& time, const std::string& salt )
{
	const auto input { time + salt };
	std::array< unsigned char, EVP_MAX_MD_SIZE > digest {};
	unsigned int size {};
	if ( EVP_Digest( input.data(), input.size(), digest.data(), &size, EVP_md5(), nullptr ) != 1 ) return {};

	std::string hex;
	for ( const auto byte : std::span { digest.data(), size } ) std::format_to( std::back_inserter( hex ), "{:02x}", byte );
	return hex;
}

bool ServerDownloadSessions::oauthEnabled( const std::string_view parser, const ParserOAuth& oauth ) const
{
	auto setting { m_oauth_settings.find( parser ) };
	if ( setting == m_oauth_settings.end() )
		setting = m_oauth_settings.emplace( std::string { parser }, config::get< bool >( parser, "oauth" ) ).first;
	return setting->second.value_or( oauth.enabled_by_default );
}

std::optional< ParserOAuth > ServerDownloadSessions::enabledOAuth( const std::string_view parser ) const
{
	if ( parser.empty() ) return std::nullopt;
	auto oauth { m_downloader.oauthFor( parser ) };
	if ( !oauth || !oauthEnabled( parser, *oauth ) ) return std::nullopt;
	return oauth;
}

runtime::Task< std::string > ServerDownloadSessions::oauthAccessToken( std::string parser )
{
	using namespace std::chrono;
	if ( m_stopping ) co_return std::string {};

	auto found { enabledOAuth( parser ) };
	if ( !found ) co_return std::string {};
	auto& config { *found };
	(void)oauthHttpsUrl( config.token_url );

	auto credentials { co_await db::findDownloaderSecrets( m_db, config.credentials_host, true ) };
	auto& state { m_oauth[ parser ] };
	if ( m_stopping || state.refreshing ) co_return std::string {};

	if ( credentials != state.credentials || config.token_url != state.token_url )
	{
		state.credentials = std::move( credentials );
		state.token_url = config.token_url;
		state.access_token.clear();
		state.retry_at = {};
	}

	const auto now { steady_clock::now() };
	if ( !state.access_token.empty() && now < state.expires ) co_return state.access_token;
	if ( isBlank( oauthClient( config, state.credentials ).id ) ||
		 isBlank( credential( state.credentials, "refresh_token" ) ) || now < state.retry_at )
		co_return std::string {};

	state.refreshing = true;
	state.retry_at = now + minutes { 1 };
	m_work.add( folly::coro::co_withExecutor( m_executor, refreshOAuthToken( std::move( parser ), std::move( config ) ) ) );
	co_return std::string {};
}

struct OAuthToken
{
	std::string access;
	std::string refresh;
	std::chrono::seconds lifetime;
};

static runtime::Task< std::expected< OAuthToken, OAuthLoginError > > exchangeToken(
	std::shared_ptr< network::NetworkContext > network,
	const ParserOAuth& config, const Json::Value& credentials, ada::url_search_params params,
	const bool authorization_code )
{
	using namespace std::chrono;
	const auto endpoint { oauthHttpsUrl( config.token_url ) };
	const auto client { oauthClient( config, credentials ) };
	params.set( "client_id", client.id );
	if ( !isBlank( client.secret ) ) params.set( "client_secret", client.secret );
	const auto form { params.to_string() };
	const auto bytes { std::as_bytes( std::span { form } ) };
	network::NetworkContext::Request request {
		.url = std::string { endpoint.get_href() },
		.method = "POST",
		.body = { bytes.begin(), bytes.end() },
		.preserve_user_agent = true,
	};
	addHeader( request, "Content-Type", "application/x-www-form-urlencoded" );
	const auto& headers { authorization_code && !config.authorization->exchange_headers.empty()
		? config.authorization->exchange_headers : config.headers };
	for ( const auto& [ name, value ] : headers ) addHeader( request, name, value );
	if ( !authorization_code && config.md5_timestamp )
	{
		const auto& signature { *config.md5_timestamp };
		const auto time { std::format( "{:%FT%T}+00:00", floor< seconds >( system_clock::now() ) ) };
		const auto hash { timestampHash( time, signature.salt ) };
		if ( hash.empty() ) co_return std::unexpected { OAuthLoginError::upstream };
		addHeader( request, signature.time_header, time );
		addHeader( request, signature.hash_header, hash );
	}

	auto result { co_await network->request( std::move( request ) ) };
	if ( !result ) co_return std::unexpected { OAuthLoginError::upstream };
	if ( result->status < 200 || result->status >= 300 )
	{
		result->body->cancel();
		const bool rejected { result->status == 400 || result->status == 401 || result->status == 403 };
		co_return std::unexpected { rejected ? OAuthLoginError::rejected : OAuthLoginError::upstream };
	}

	const auto text { co_await js::fetch::readResponseText( result->body ) };
	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	Json::Value response;
	if ( !reader->parse( text.data(), text.data() + text.size(), &response, nullptr ) || !response.isObject() )
		co_return std::unexpected { OAuthLoginError::upstream };
	if ( !response[ "error" ].isNull() ) co_return std::unexpected { OAuthLoginError::rejected };

	const auto& token { config.response_key && response[ *config.response_key ].isObject()
		? response[ *config.response_key ] : response };
	auto access { credential( token, "access_token" ) };
	const auto& expires { token[ "expires_in" ] };
	if ( access.empty() || !isVisibleAscii( access ) || !expires.isInt() || expires.asInt() < 2 )
		co_return std::unexpected { OAuthLoginError::upstream };

	co_return OAuthToken { std::move( access ), credential( token, "refresh_token" ), seconds { expires.asInt() } };
}

void ServerDownloadSessions::activateOAuthToken(
	OAuthState& state, const ParserOAuth& config, Json::Value credentials,
	std::string token, const std::chrono::seconds lifetime )
{
	using namespace std::chrono;
	state.credentials = std::move( credentials );
	state.token_url = config.token_url;
	state.access_token = std::move( token );
	state.retry_at = {};
	state.expires = steady_clock::now() + lifetime - std::min( seconds { 60 }, lifetime / 2 );
	if ( !m_stopping ) m_subscription_wake.requestCancellation();
}

runtime::Task<> ServerDownloadSessions::refreshOAuthToken( std::string parser, ParserOAuth config )
try
{
	auto& state { m_oauth.at( parser ) };
	const auto reset { folly::makeGuard( [ &state ] { state.refreshing = false; } ) };
	if ( m_stopping ) co_return;

	const auto refresh_token { credential( state.credentials, "refresh_token" ) };
	ada::url_search_params params;
	for ( const auto& [ name, value ] : config.token_parameters ) params.append( name, value );
	params.set( "grant_type", "refresh_token" );
	params.set( "refresh_token", refresh_token );
	auto token { co_await folly::coro::co_withCancellation( m_oauth_cancellation.getToken(),
		exchangeToken( m_downloader.networkContext(), config, state.credentials, std::move( params ), false ) ) };
	if ( !token )
	{
		if ( token.error() == OAuthLoginError::rejected ) state.retry_at = std::chrono::steady_clock::time_point::max();
		log::warn( "OAuth token refresh for {} failed; work remains pending", parser );
		co_return;
	}

	auto credentials { state.credentials };
	if ( !isBlank( token->refresh ) && token->refresh != refresh_token )
	{
		credentials[ "refresh_token" ] = token->refresh;
		// Leave a concurrent credential edit in place.
		if ( !co_await db::replaceDownloaderSecret( m_db, config.credentials_host, state.credentials, credentials ) )
			co_return;
	}
	activateOAuthToken( state, config, std::move( credentials ), std::move( token->access ), token->lifetime );
}
catch ( const std::exception& )
{
	if ( !m_stopping ) log::warn( "OAuth token refresh for {} failed; work remains pending", parser );
}

runtime::Task< std::vector< OAuthProvider > > ServerDownloadSessions::oauthProviders() const
{
	co_return co_await folly::coro::co_withExecutor( m_executor,
		[]( const ServerDownloadSessions& service ) -> runtime::Task< std::vector< OAuthProvider > >
		{
			std::vector< OAuthProvider > providers;
			std::set< std::string > seen;
			for ( const auto& generator : service.m_downloader.generators() )
			{
				if ( !seen.insert( generator.parser ).second ) continue;
				if ( const auto config { service.enabledOAuth( generator.parser ) }; config && config->authorization )
					providers.push_back( { generator.parser, config->credentials_host, config->setup_instructions } );
			}
			co_return providers;
		}( *this ) );
}

runtime::Task< std::expected< OAuthLogin, OAuthLoginError > > ServerDownloadSessions::beginOAuth(
	std::string parser, std::string owner )
{
	co_return co_await folly::coro::co_withExecutor( m_executor,
		beginOAuthOnExecutor( std::move( parser ), std::move( owner ) ) );
}

runtime::Task< std::expected< OAuthLogin, OAuthLoginError > > ServerDownloadSessions::beginOAuthOnExecutor(
	std::string parser, std::string owner )
{
	using namespace std::chrono;
	if ( m_stopping ) co_return std::unexpected { OAuthLoginError::unavailable };
	auto config { enabledOAuth( parser ) };
	if ( !config || !config->authorization ) co_return std::unexpected { OAuthLoginError::unknown_provider };

	auto credentials { co_await db::findDownloaderSecrets( m_db, config->credentials_host, true ) };
	if ( m_stopping ) co_return std::unexpected { OAuthLoginError::unavailable };
	auto client { oauthClient( *config, credentials ) };
	if ( isBlank( client.id ) ) co_return std::unexpected { OAuthLoginError::missing_client };

	const auto now { steady_clock::now() };
	std::erase_if( m_oauth_attempts, [ & ]( const auto& entry )
	{
		const auto& attempt { entry.second };
		return attempt.expires <= now || ( attempt.owner == owner && attempt.parser == parser );
	} );
	if ( m_oauth_attempts.size() >= 128 ) co_return std::unexpected { OAuthLoginError::busy };

	const auto& authorization { *config->authorization };
	auto url { oauthHttpsUrl( authorization.url ) };
	const auto redirect { oauthHttpsUrl( authorization.redirect_uri ) };
	if ( !redirect.get_search().empty() ) throw std::runtime_error { "OAuth callback must have no query" };
	(void)oauthHttpsUrl( config->token_url );
	auto verifier { randomOAuthValue() };
	auto state { authorization.send_state ? randomOAuthValue() : std::string {} };
	ada::url_search_params params { url.get_search() };
	for ( const auto& [ name, value ] : authorization.parameters ) params.set( name, value );
	params.set( "code_challenge", oauthCodeChallenge( verifier ) );
	params.set( "code_challenge_method", "S256" );
	if ( authorization.send_client_id ) params.set( "client_id", client.id );
	if ( authorization.send_redirect_uri ) params.set( "redirect_uri", authorization.redirect_uri );
	if ( authorization.send_state ) params.set( "state", state );
	url.set_search( params.to_string() );

	OAuthLogin login { randomOAuthValue(), std::string { url.get_href() }, authorization.redirect_uri };
	m_oauth_attempts.emplace( login.id, OAuthAttempt { std::move( parser ), std::move( owner ), std::move( verifier ),
		std::move( state ), std::move( *config ), std::move( client ), now + minutes { 10 } } );
	co_return login;
}

runtime::Task< std::expected< std::string, OAuthLoginError > > ServerDownloadSessions::completeOAuth(
	std::string id, std::string callback, std::string owner )
{
	co_return co_await folly::coro::co_withExecutor( m_executor,
		completeOAuthOnExecutor( std::move( id ), std::move( callback ), std::move( owner ) ) );
}

runtime::Task< std::expected< std::string, OAuthLoginError > > ServerDownloadSessions::completeOAuthOnExecutor(
	std::string id, std::string callback, std::string owner )
{
	if ( m_stopping ) co_return std::unexpected { OAuthLoginError::unavailable };
	const auto found { m_oauth_attempts.find( id ) };
	if ( found == m_oauth_attempts.end() || found->second.owner != owner )
		co_return std::unexpected { OAuthLoginError::expired };
	const auto& pending { found->second };
	if ( pending.expires <= std::chrono::steady_clock::now() )
	{
		m_oauth_attempts.erase( found );
		co_return std::unexpected { OAuthLoginError::expired };
	}
	const auto config { enabledOAuth( pending.parser ) };
	const auto& authorization { *pending.provider.authorization };
	if ( !config || !config->authorization || config->token_url != pending.provider.token_url ||
		 config->credentials_host != pending.provider.credentials_host ||
		 config->authorization->redirect_uri != authorization.redirect_uri )
		co_return std::unexpected { OAuthLoginError::unknown_provider };

	const auto code { oauthCallbackCode( callback, authorization.redirect_uri, pending.state ) };
	if ( !code ) co_return std::unexpected { OAuthLoginError::invalid_callback };

	auto& state { m_oauth[ pending.parser ] };
	if ( state.refreshing ) co_return std::unexpected { OAuthLoginError::busy };
	auto attempt { std::move( m_oauth_attempts.extract( found ).mapped() ) };
	state.refreshing = true;
	const auto reset { folly::makeGuard( [ &state ] { state.refreshing = false; } ) };

	// The validated callback is single-use, including after an exchange failure.
	const auto current { co_await db::findDownloaderSecrets( m_db, attempt.provider.credentials_host, true ) };
	if ( m_stopping ) co_return std::unexpected { OAuthLoginError::unavailable };
	if ( oauthClient( *config, current ) != attempt.client )
		co_return std::unexpected { OAuthLoginError::busy };
	ada::url_search_params params;
	const auto& exchange { *attempt.provider.authorization };
	for ( const auto& [ name, value ] : exchange.exchange_parameters ) params.set( name, value );
	params.set( "grant_type", "authorization_code" );
	params.set( "code", *code );
	params.set( "code_verifier", attempt.verifier );
	params.set( "redirect_uri", exchange.redirect_uri );
	auto result { co_await folly::coro::co_awaitTry( folly::coro::co_withCancellation( m_oauth_cancellation.getToken(),
		folly::coro::timeout( exchangeToken( m_downloader.networkContext(), attempt.provider, current,
			std::move( params ), true ), std::chrono::seconds { 20 } ) ) ) };
	if ( m_stopping ) co_return std::unexpected { OAuthLoginError::unavailable };
	if ( result.hasException() ) co_return std::unexpected { OAuthLoginError::upstream };
	auto& token { result.value() };
	if ( !token ) co_return std::unexpected { token.error() };
	if ( isBlank( token->refresh ) ) co_return std::unexpected { OAuthLoginError::upstream };

	auto updated { current };
	updated[ "refresh_token" ] = token->refresh;
	if ( !co_await db::replaceDownloaderSecret( m_db, attempt.provider.credentials_host, current, updated ) )
		co_return std::unexpected { OAuthLoginError::busy };

	activateOAuthToken( state, attempt.provider, std::move( updated ), std::move( token->access ), token->lifetime );
	co_return attempt.provider.credentials_host;
}

void ServerDownloadSessions::deferAuthorization( const DeferredWork& deferred )
{
	const auto& work { deferred.work };
	sessionChanged( work.session, work.id );
	if ( !m_auth_deferred.insert_or_assign( work.id, deferred ).second ) return;
	Json::Value data;
	data[ "status" ] = "pending";
	data[ "message" ] = "Waiting for OAuth authorization";
	notifyProgress( downloadProgress( work.session, work.id ), "item.finished", std::move( data ) );
}

runtime::Task<> ServerDownloadSessions::resumeAuthorizedWork()
{
	const auto now { std::chrono::steady_clock::now() };
	std::erase_if( m_oauth_attempts, [ now ]( const auto& entry ) { return entry.second.expires <= now; } );

	std::set< std::string > providers;
	for ( const auto& deferred : m_auth_deferred | std::views::values ) providers.insert( deferred.parser );

	for ( const auto& parser : providers )
	{
		if ( enabledOAuth( parser ) )
		{
			const auto token { co_await folly::coro::co_awaitTry( oauthAccessToken( parser ) ) };
			if ( token.hasException() || token.value().empty() ) continue;
		}
		if ( m_stopping ) co_return;

		for ( auto work { m_auth_deferred.begin() }; work != m_auth_deferred.end(); )
		{
			if ( work->second.parser != parser )
			{
				++work;
				continue;
			}
			auto deferred { m_auth_deferred.extract( work++ ) };
			auto& entry { deferred.mapped() };
			schedule( std::span { &entry.work, 1 }, entry.subscription, entry.subscription_check,
				std::move( entry.subscription_run ) );
		}
	}
}

} // namespace idhan::downloader
