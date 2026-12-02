#include "ParserRegistry.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <utility>
#include <variant>

#include "ParserInstance.hpp"
#include "ParserScript.hpp"
#include "SensitiveQuery.hpp"
#include "URLHostname.hpp"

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

			std::optional< ParserManifest > manifest {};
			if ( has_manifest ) manifest = explore_instance->manifest();

			std::vector< URLClass > url_classes {};
			if ( has_url_classes ) url_classes = explore_instance->urlClasses();

			if ( manifest )
			{
				spdlog::trace(
					"Decoded parser manifest for {}: id={}, version={}",
					path.filename().string(),
					manifest->m_id,
					manifest->m_version );
				idhan::downloader::addSensitiveQueryParameters( manifest->m_sensitive_query );
				addParser(
					RegisteredParser {
						.id = manifest->m_id,
						.script = std::move( script ),
					         .supports_discovery = !manifest->m_discoveries.empty() } );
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

std::optional< RegisteredParser > ParserRegistry::findParser( const std::string_view id ) const
{
	const auto parser { std::ranges::find( m_parsers, id, &RegisteredParser::id ) };
	if ( parser == m_parsers.end() ) return std::nullopt;

	return *parser;
}

void ParserRegistry::addParser( RegisteredParser parser )
{
	if ( findParser( parser.id ) )
	{
		spdlog::warn( "Skipping duplicate parser {}", parser.id );
		return;
	}

	m_parsers.push_back( std::move( parser ) );
}

void ParserRegistry::addUrlClass( URLClass url_class )
{
	const auto existing { std::ranges::find( m_url_classes, url_class.m_id, &URLClass::m_id ) };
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

static void addHostLane( idhan::network::HostLanes& lanes, const std::string_view host, const RequestRatePolicy& rate )
{
	const auto* configured { std::get_if< RequestRate >( &rate ) };
	const bool share_subdomains { configured != nullptr && configured->m_shared_subdomains };
	lanes.add( host, share_subdomains, lanePolicy( rate ) );
}

std::optional< idhan::network::HostLanes > ParserRegistry::learnHost(
	const std::string_view parser_id,
	const ada::url_aggregator& origin,
	const std::string_view class_id )
{
	const auto parser { findParser( parser_id ) };
	if ( !parser || !parser->supports_discovery ) return std::nullopt;

	const auto url_class { std::ranges::find( m_url_classes, class_id, &URLClass::m_id ) };
	if ( url_class == m_url_classes.end() || url_class->m_parser != parser_id ) return std::nullopt;

	const std::string hostname { idhan::downloader::normalizeHostname( origin.get_hostname() ) };
	m_learned_hosts.emplace( origin.get_origin(), url_class->m_id );
	idhan::network::HostLanes lanes;
	addHostLane( lanes, hostname, url_class->m_request_rate );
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
	const auto normalized { idhan::downloader::normalizeQuery( url, true ) };
	for ( auto& url_class : m_url_classes )
	{
		const auto& candidate { url_class.m_sort_query ? normalized : url };
		auto match { url_class.tryMatch( candidate ) };
		if ( !match ) continue;

		std::optional< RegisteredParser > parser {};
		if ( url_class.m_parser ) parser = findParser( *url_class.m_parser );

		std::shared_ptr< ParserScript > script {};
		if ( parser ) script = parser->script;

		return ParserInfo { .script = std::move( script ), .match = std::move( *match ) };
	}

	const auto origin { url.get_origin() };
	for ( auto& url_class : m_url_classes )
	{
		if ( !m_learned_hosts.contains( { origin, url_class.m_id } ) ) continue;

		const auto& candidate { url_class.m_sort_query ? normalized : url };
		auto match { url_class.matchPatterns( candidate ) };
		if ( !match ) continue;

		const auto parser { findParser( match->identity.parser ) };
		if ( !parser ) continue;

		return ParserInfo { .script = parser->script, .match = std::move( *match ) };
	}

	return std::nullopt;
}

std::vector< std::shared_ptr< ParserScript > > ParserRegistry::discoveryScripts() const
{
	std::vector< std::shared_ptr< ParserScript > > scripts;
	for ( const auto& parser : m_parsers )
	{
		if ( parser.supports_discovery ) scripts.push_back( parser.script );
	}

	return scripts;
}

std::vector< URLClass > ParserRegistry::urlClassesFor( const ParserScript& script ) const
{
	const auto parser {
		std::ranges::find( m_parsers, &script, []( const RegisteredParser& entry ) { return entry.script.get(); } )
	};
	if ( parser == m_parsers.end() ) return {};

	std::vector< URLClass > url_classes {};
	for ( const auto& url_class : m_url_classes )
	{
		if ( url_class.m_parser == parser->id ) url_classes.push_back( url_class );
	}

	return url_classes;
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
			addHostLane( lanes, host.name, rate );
		}
	}

	return lanes;
}
