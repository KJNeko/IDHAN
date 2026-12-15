#include "ParserRegistry.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <variant>

#include "ParserInstance.hpp"
#include "ParserScript.hpp"
#include "SensitiveQuery.hpp"
#include "URLHostname.hpp"
#include "url/Url.hpp"

static constexpr idhan::network::HostLaneRate unrated_class_rate {
	.requests = 1,
	.window = std::chrono::seconds { 5 }
};

static idhan::network::HostLanePolicy lanePolicy( const RequestRatePolicy& rate )
{
	idhan::network::HostLanePolicy policy {};
	if ( std::holds_alternative< std::monostate >( rate ) ) policy.rate = unrated_class_rate;

	const auto* configured { std::get_if< RequestRate >( &rate ) };
	if ( configured )
	{
		policy.concurrency = configured->m_concurrency.value_or( policy.concurrency );
		if ( configured->m_requests )
		{
			policy.rate = idhan::network::HostLaneRate {
				.requests = *configured->m_requests,
				.window = std::chrono::seconds { *configured->m_seconds },
				.spread = configured->m_spread
			};
		}
	}

	return policy;
}

ParserRegistry::ParserRegistry( std::filesystem::path search_dir )
{
	std::vector< std::filesystem::path > bundles;
	for ( const auto& file : std::filesystem::directory_iterator( search_dir ) )
	{
		if ( !file.is_regular_file() ) continue;

		const auto extension { file.path().extension() };
		const bool is_bundle { extension == ".js" || extension == ".mjs" };
		if ( is_bundle ) bundles.push_back( file.path() );
	}

	std::ranges::sort( bundles );
	for ( const auto& path : bundles )
	{
		try
		{
			auto script { readScript( path ) };
			const auto explore_instance { script->createInstance() };
			const bool has_manifest { explore_instance->hasManifest() };
			const bool has_url_classes { explore_instance->hasUrlClass() };
			const bool has_neither { !has_manifest && !has_url_classes };
			if ( has_neither ) throw std::runtime_error( "Module has neither parser metadata nor URL classes" );

			std::vector< URLClass > url_classes {};
			if ( has_url_classes ) url_classes = explore_instance->urlClasses();

			if ( has_manifest )
			{
				auto manifest { explore_instance->manifest() };
				spdlog::trace(
					"Decoded parser manifest for {}: id={}, version={}",
					path.filename().string(),
					manifest.m_id,
					manifest.m_version );
				idhan::downloader::addSensitiveQueryParameters( manifest.m_sensitive_query );
				addParser(
					RegisteredParser {
						.id = manifest.m_id,
						.script = std::move( script ),
						.supports_discovery = !manifest.m_discoveries.empty(),
						.manifest = std::move( manifest ) } );
			}

			spdlog::info( "Registered module {} with {} URL classes", path.filename().string(), url_classes.size() );
			for ( auto& url_class : url_classes ) addUrlClass( std::move( url_class ) );
		}
		catch ( const std::exception& error )
		{
			spdlog::error( "Failed to load parser {}: {}", path.string(), error.what() );
		}
	}
}

std::shared_ptr< const RegisteredParser > ParserRegistry::findParser( const std::string_view id ) const
{
	const auto parser { std::ranges::find( m_parsers, id, &RegisteredParser::id ) };
	if ( parser == m_parsers.end() ) return nullptr;

	return *parser;
}

std::shared_ptr< const RegisteredParser > ParserRegistry::requireParser( const std::string_view id ) const
{
	auto parser { findParser( id ) };
	if ( !parser ) throw std::invalid_argument { "Unknown parser: " + std::string { id } };

	return parser;
}

std::string generatorKey( const std::string_view parser, const std::string_view generator )
{
	std::string key { parser };
	key += ':';
	key += generator;
	return key;
}

std::pair< const RegisteredParser&, const ParserHandler& > ParserRegistry::requireGenerator(
	const std::string_view key ) const
{
	const auto entry { m_generators.find( key ) };
	if ( entry == m_generators.end() ) throw std::invalid_argument { "Unknown generator: " + std::string { key } };

	const auto [ parser_index, handler_index ] { entry->second };
	const auto& parser { *m_parsers[ parser_index ] };
	const auto& handler { parser.manifest.m_handlers[ handler_index ] };
	if ( handler.m_url_only )
		throw std::invalid_argument { "Generator requires URL submission: " + std::string { key } };

	return { parser, handler };
}

std::vector< GeneratorInfo > ParserRegistry::generators() const
{
	std::vector< GeneratorInfo > result;
	for ( const auto& registered : m_parsers )
	{
		const auto& parser { *registered };
		for ( const auto& handler : parser.manifest.m_handlers )
		{
			if ( handler.m_url_only ) continue;

			result.push_back( { parser.id, handler.m_id, handler.m_parameters, sitesFor( parser.id, handler.m_id ) } );
		}
	}

	return result;
}

std::vector< std::string > ParserRegistry::sitesFor( const std::string_view parser, const std::string_view generator )
	const
{
	const std::lock_guard lock { m_url_mutex };
	std::set< std::string > sites;
	for ( const auto& url_class : m_url_classes )
	{
		if ( url_class.m_parser != parser ) continue;

		const bool supports_generator { std::ranges::any_of(
			url_class.m_url_patterns,
			[ generator ]( const URLPattern& pattern ) { return pattern.m_generator == generator; } ) };
		if ( !supports_generator ) continue;

		for ( const auto& host : url_class.m_hosts )
		{
			if ( host.name.contains( '*' ) ) continue;

			const auto parsed_e { ada::parse< ada::url_aggregator >( "https://" + host.name ) };
			if ( parsed_e.has_value() ) sites.emplace( parsed_e.value().get_origin() );
		}

		for ( const auto& [ origin, class_ids ] : m_learned_hosts )
		{
			if ( class_ids.contains( url_class.m_id ) ) sites.insert( origin );
		}
	}

	return { sites.begin(), sites.end() };
}

void ParserRegistry::addParser( RegisteredParser parser )
{
	if ( findParser( parser.id ) )
	{
		spdlog::warn( "Skipping duplicate parser {}", parser.id );
		return;
	}

	const auto parser_index { m_parsers.size() };
	std::map< std::string, GeneratorIndex, std::less<> > generators;
	const auto& handlers { parser.manifest.m_handlers };
	for ( std::size_t index {}; index < handlers.size(); ++index )
	{
		auto key { generatorKey( parser.id, handlers[ index ].m_id ) };
		if ( m_generators.contains( key ) ) throw std::invalid_argument { "Duplicate generator key: " + key };

		generators.try_emplace( std::move( key ), GeneratorIndex { parser_index, index } );
	}

	m_parsers.push_back( std::make_shared< const RegisteredParser >( std::move( parser ) ) );
	m_generators.merge( generators );
}

std::vector< URLClass >::iterator ParserRegistry::findUrlClass( const std::string_view id )
{
	return std::ranges::find( m_url_classes, id, &URLClass::m_id );
}

void ParserRegistry::addUrlClass( URLClass url_class )
{
	idhan::downloader::addSensitiveQueryParameters( url_class.m_ephemeral_query );

	const auto existing { findUrlClass( url_class.m_id ) };
	if ( existing == m_url_classes.end() )
	{
		m_url_classes.push_back( std::move( url_class ) );
		return;
	}

	if ( existing->m_version >= url_class.m_version )
	{
		spdlog::warn(
			"Skipping URL class {} v{}; v{} is already registered",
			url_class.m_id,
			url_class.m_version,
			existing->m_version );
		return;
	}

	*existing = std::move( url_class );
}

static void addHostLane(
	idhan::network::HostLanes& lanes,
	const std::string_view host,
	const RequestRatePolicy& rate,
	std::optional< std::string > user_agent,
	std::span< const URLClassRetry > retries = {} )
{
	const auto* configured { std::get_if< RequestRate >( &rate ) };
	const bool share_subdomains { configured != nullptr && configured->m_shared_subdomains };
	auto policy { lanePolicy( rate ) };
	policy.user_agent = std::move( user_agent );
	for ( const auto& retry : retries )
	{
		const std::chrono::duration< double > wait { retry.m_wait.value_or( 0 ) };
		policy.retries.push_back(
			{ retry.m_code, retry.m_count, std::chrono::ceil< std::chrono::milliseconds >( wait ) } );
	}
	lanes.add( host, share_subdomains, std::move( policy ) );
}

std::optional< idhan::network::HostLanes > ParserRegistry::learnHost(
	const std::string_view parser_id,
	const ada::url_aggregator& origin,
	const std::string_view class_id )
{
	const std::lock_guard lock { m_url_mutex };
	const auto parser { findParser( parser_id ) };
	if ( !parser || !parser->supports_discovery ) return std::nullopt;

	const auto url_class { findUrlClass( class_id ) };
	if ( url_class == m_url_classes.end() || url_class->m_parser != parser_id ) return std::nullopt;

	const std::string hostname { idhan::downloader::normalizeHostname( origin.get_hostname() ) };
	m_learned_hosts[ origin.get_origin() ].insert( url_class->m_id );
	idhan::network::HostLanes lanes;
	addHostLane( lanes, hostname, url_class->m_request_rate, url_class->m_user_agent );
	return lanes;
}

std::optional< ParserInfo > ParserRegistry::tryParseUrl( const std::string& url )
{
	auto url_e { ada::parse< ada::url_aggregator >( url ) };
	if ( !url_e.has_value() )
	{
		return std::nullopt;
	}

	const auto& parsed_url { url_e.value() };
	return tryParseUrl( parsed_url );
}

std::optional< ParserInfo > ParserRegistry::tryParseUrl( const ada::url_aggregator& url )
{
	const std::lock_guard lock { m_url_mutex };
	for ( auto& url_class : m_url_classes )
	{
		auto match { url_class.tryMatch( url ) };
		if ( !match ) continue;

		std::shared_ptr< const RegisteredParser > parser;
		if ( url_class.m_parser ) parser = findParser( *url_class.m_parser );

		return ParserInfo { .registered = std::move( parser ), .match = std::move( *match ) };
	}

	const auto learned { m_learned_hosts.find( url.get_origin() ) };
	if ( learned == m_learned_hosts.end() ) return std::nullopt;

	for ( auto& url_class : m_url_classes )
	{
		if ( !learned->second.contains( url_class.m_id ) ) continue;

		auto match { url_class.matchPatterns( url ) };
		if ( !match ) continue;

		auto parser { findParser( match->identity.parser ) };
		if ( !parser ) continue;

		return ParserInfo { .registered = std::move( parser ), .match = std::move( *match ) };
	}

	return std::nullopt;
}

std::vector< std::shared_ptr< const RegisteredParser > > ParserRegistry::discoveryParsers() const
{
	std::vector< std::shared_ptr< const RegisteredParser > > parsers;
	for ( const auto& parser : m_parsers )
	{
		if ( parser->supports_discovery ) parsers.push_back( parser );
	}

	return parsers;
}

std::optional< URLMatch > ParserRegistry::matchClass( const ada::url_aggregator& url, const std::string_view class_id )
{
	const std::lock_guard lock { m_url_mutex };
	const auto url_class { findUrlClass( class_id ) };
	if ( url_class == m_url_classes.end() ) return std::nullopt;

	return url_class->matchPatterns( url );
}

idhan::downloader::URLIdentity ParserRegistry::identify( const ada::url_aggregator& url )
{
	if ( auto parsed { tryParseUrl( url ) } ) return std::move( parsed->match.identity );

	for ( const auto& url_class : m_url_classes )
	{
		if ( !url_class.matchesHost( url ) ) continue;

		return url_class.identity(
			url,
			[ &url_class ]( const std::string_view name ) { return !url_class.dropsQueryParameter( name ); },
			true );
	}

	const auto normalized { idhan::downloader::normalizeQuery( url ) };
	const std::string href { normalized.get_href() };
	return { .normalized = href, .canonical_url = href };
}

idhan::network::HostLanes ParserRegistry::hostLanes() const
{
	idhan::network::HostLanes lanes {};
	for ( const auto& url_class : m_url_classes )
	{
		for ( const auto& host : url_class.m_hosts )
		{
			const bool host_rated { !std::holds_alternative< std::monostate >( host.m_request_rate ) };
			const auto& rate { host_rated ? host.m_request_rate : url_class.m_request_rate };
			const auto& user_agent { host.m_user_agent ? host.m_user_agent : url_class.m_user_agent };
			addHostLane( lanes, host.name, rate, user_agent, host.m_retry );
		}
	}

	return lanes;
}
