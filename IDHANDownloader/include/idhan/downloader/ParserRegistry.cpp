

#include "ParserRegistry.hpp"

#include <spdlog/spdlog.h>

#include <chrono>
#include <stdexcept>
#include <utility>
#include <variant>

#include "ParserInstance.hpp"
#include "ParserScript.hpp"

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

ParserRegistry::ParserRegistry( std::filesystem::path search_dir ) : m_dir( std::move( search_dir ) )
{
	for ( const auto& file : std::filesystem::directory_iterator( m_dir ) )
	{
		if ( !file.is_regular_file() ) continue;

		if ( file.path().extension() != ".js" ) continue;

		try
		{
			auto script { readScript( file.path() ) };
			const auto explore_instance { script->createInstance() };
			Entry entry { std::move( script ) };

			if ( explore_instance->hasManifest() )
			{
				entry.manifest.emplace( explore_instance->manifest() );
				spdlog::trace(
					"Decoded parser manifest for {}: id={}, version={}",
					file.path().filename().string(),
					entry.manifest->m_id,
					entry.manifest->m_version );
				entry.url_classes = entry.manifest->m_url_classes;
			}
			else if ( explore_instance->hasUrlClass() )
			{
				entry.url_classes = explore_instance->urlClasses();
			}
			else
			{
				throw std::runtime_error( "Module has neither parser metadata nor URL classes" );
			}

			spdlog::info(
				"Registered module {} with {} URL classes", file.path().filename().string(), entry.url_classes.size() );
			m_parsers.push_back( std::move( entry ) );
		}
		catch ( const std::exception& error )
		{
			spdlog::error( "Failed to load parser {}: {}", file.path().string(), error.what() );
		}
	}
}

std::optional< ParserInfo > ParserRegistry::tryParseUrl( const std::string& url )
{
	auto url_e { ada::parse< ada::url_aggregator >( url ) };
	if ( !url_e.has_value() )
	{
		return std::nullopt;
	}

	const auto& parsed_url { url_e.value() };
	for ( auto& entry : m_parsers )
	{
		for ( auto& url_class : entry.url_classes )
		{
			auto match { url_class.tryMatch( parsed_url ) };
			if ( match.has_value() )
			{
				return ParserInfo { .script = entry.script, .match = std::move( match.value() ) };
			}
		}
	}

	return std::nullopt;
}

std::vector< std::shared_ptr< ParserScript > > ParserRegistry::discoveryScripts() const
{
	std::vector< std::shared_ptr< ParserScript > > scripts;
	for ( const auto& entry : m_parsers )
	{
		if ( entry.manifest && !entry.manifest->m_discoveries.empty() ) scripts.push_back( entry.script );
	}

	return scripts;
}

idhan::network::HostLanes ParserRegistry::hostLanes() const
{
	idhan::network::HostLanes lanes {};
	for ( const auto& entry : m_parsers )
	{
		for ( const auto& url_class : entry.url_classes )
		{
			for ( const auto& host : url_class.m_hosts )
			{
				const bool host_rated { !std::holds_alternative< std::monostate >( host.m_request_rate ) };
				const auto& rate { host_rated ? host.m_request_rate : url_class.m_request_rate };
				const auto* configured { std::get_if< RequestRate >( &rate ) };
				const bool share_subdomains { configured != nullptr && configured->m_shared_subdomains };
				lanes.add( host.name, share_subdomains, lanePolicy( rate ) );
			}
		}
	}

	return lanes;
}
