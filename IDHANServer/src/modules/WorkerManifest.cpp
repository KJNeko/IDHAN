#include <format>

#include "WorkerProcess.hpp"

namespace idhan::modules
{

// The caller may terminate the worker on failure. Always release the manifest
// lock first because termination also takes it to settle outstanding waiters.
std::expected< void, std::string > WorkerProcess::acceptManifest( const Json::Value& modules )
{
	if ( !modules.isArray() ) return std::unexpected( "manifest has no module array" );

	std::vector< ipc::ManifestEntry > entries {};
	for ( const auto& entry : modules )
	{
		auto parsed { ipc::manifestEntryFromJson( entry ) };
		if ( !parsed ) return std::unexpected( std::format( "unparseable manifest entry: {}", parsed.error() ) );
		if ( parsed->index != entries.size() )
			return std::unexpected( "manifest module indexes are not contiguous and in factory order" );

		entries.emplace_back( std::move( *parsed ) );
	}

	auto signature { ipc::manifestSignature( entries ) };
	if ( !m_settings.expected_signature.empty() && signature != m_settings.expected_signature )
		return std::unexpected( "worker no longer matches the registered manifest" );

	const std::lock_guard guard { m_manifest_mutex };
	if ( m_manifest_seen ) return std::unexpected( "sent more than one manifest" );

	m_manifest = std::move( entries );
	m_signature = std::move( signature );
	m_manifest_seen = true;
	return {};
}

} // namespace idhan::modules
