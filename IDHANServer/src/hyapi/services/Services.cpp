#include "Services.hpp"

#include <algorithm>
#include <array>

#include "filesystem/clusters/ClusterManager.hpp"
#include "hyapi/constants/ServiceTypes.hpp"
#include "idhan/db/DBContext.hpp"
#include "logging/format_ns.hpp"

namespace idhan::hyapi
{

struct FixedService
{
	std::string_view key_source;
	std::string_view name;
	std::size_t type;
};

static constexpr std::array< FixedService, 6 > FIXED_SERVICES { {
	{ "repository updates", "repository updates", hydrus::gen_constants::LOCAL_FILE_UPDATE_DOMAIN },
	{ "all local files", "hydrus local file storage", hydrus::gen_constants::HYDRUS_LOCAL_FILE_STORAGE },
	{ "all local media", "combined local file domains", hydrus::gen_constants::COMBINED_LOCAL_FILE_DOMAINS },
	{ "all known files", "all known files", hydrus::gen_constants::COMBINED_FILE },
	{ "all known tags", "all known tags", hydrus::gen_constants::COMBINED_TAG },
	{ "trash", "trash", hydrus::gen_constants::LOCAL_FILE_TRASH_DOMAIN },
} };

static constexpr std::string_view TAG_DOMAIN_PREFIX { "idhan tag domain " };
static constexpr std::string_view FILE_CLUSTER_PREFIX { "idhan file cluster " };

std::string encodeServiceKey( const std::string_view identifier )
{
	static constexpr std::string_view digits { "0123456789abcdef" };

	std::string key {};
	key.reserve( identifier.size() * 2 );

	for ( const char character : identifier )
	{
		const auto value { static_cast< unsigned char >( character ) };
		key.push_back( digits[ value >> 4 ] );
		key.push_back( digits[ value & 0x0F ] );
	}

	return key;
}

std::string tagDomainServiceKey( const TagDomainID tag_domain_id )
{
	return encodeServiceKey( format_ns::format( "{}{}", TAG_DOMAIN_PREFIX, tag_domain_id ) );
}

std::string fileClusterServiceKey( const ClusterID cluster_id )
{
	return encodeServiceKey( format_ns::format( "{}{}", FILE_CLUSTER_PREFIX, cluster_id ) );
}

static ServiceInfo makeService( std::string key, std::string name, const std::size_t type )
{
	return ServiceInfo {
		.key = std::move( key ), .name = std::move( name ), .type = type, .type_pretty = servicePrettyName( type )
	};
}

runtime::Task< std::vector< ServiceInfo > > listServices( db::DBContext& db )
{
	const auto tag_domains {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    tag_domain_id,
					    domain_name
					FROM tag_domains
					ORDER BY
					    tag_domain_id
				)SQL" )
			.rows< TagDomainID, std::string >()
	};

	const auto clusters { filesystem::ClusterManager::getInstance().list() };

	std::vector< ServiceInfo > services {};

	for ( const auto& [ tag_domain_id, domain_name ] : tag_domains )
		services
			.emplace_back(
				makeService( tagDomainServiceKey( tag_domain_id ), domain_name, hydrus::gen_constants::LOCAL_TAG ) )
			.tag_domain = tag_domain_id;

	for ( const auto& cluster : clusters )
		services
			.emplace_back( makeService(
				fileClusterServiceKey( cluster.id ),
				cluster.name.value_or( cluster.path.string() ),
				hydrus::gen_constants::LOCAL_FILE_DOMAIN ) )
			.cluster = cluster.id;

	for ( const auto& fixed : FIXED_SERVICES )
		services.emplace_back(
			makeService( encodeServiceKey( fixed.key_source ), std::string( fixed.name ), fixed.type ) );

	co_return services;
}

static Json::Value serviceValue( const ServiceInfo& service, const bool include_key )
{
	Json::Value value { Json::objectValue };

	value[ "name" ] = service.name;
	if ( include_key ) value[ "service_key" ] = service.key;
	value[ "type" ] = static_cast< Json::UInt64 >( service.type );
	value[ "type_pretty" ] = std::string( service.type_pretty );

	return value;
}

Json::Value servicesDict( const std::span< const ServiceInfo > services )
{
	Json::Value json { Json::objectValue };

	for ( const auto& service : services ) json[ service.key ] = serviceValue( service, false );

	return json;
}

Json::Value servicesList( const std::span< const ServiceInfo > services )
{
	Json::Value json { Json::arrayValue };

	for ( const auto& service : services ) json.append( serviceValue( service, true ) );

	return json;
}

Json::Value servicesOfType( const std::span< const ServiceInfo > services, const std::size_t type )
{
	Json::Value json { Json::arrayValue };

	for ( const auto& service : services )
	{
		if ( service.type == type ) json.append( serviceValue( service, true ) );
	}

	return json;
}

static std::optional< ServiceInfo > findService(
	const std::span< const ServiceInfo > services,
	std::string ServiceInfo::* const field,
	const std::string_view value )
{
	const auto found { std::ranges::find( services, value, field ) };
	if ( found == services.end() ) return std::nullopt;

	return *found;
}

std::optional< ServiceInfo > findServiceByKey(
	const std::span< const ServiceInfo > services,
	const std::string_view key )
{
	return findService( services, &ServiceInfo::key, key );
}

std::optional< ServiceInfo > findServiceByName(
	const std::span< const ServiceInfo > services,
	const std::string_view name )
{
	return findService( services, &ServiceInfo::name, name );
}

} // namespace idhan::hyapi
