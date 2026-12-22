#pragma once

#include <json/value.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::hyapi
{

struct ServiceInfo
{
	std::string key;
	std::string name;
	std::size_t type;
	std::string_view type_pretty;
	std::optional< TagDomainID > tag_domain {};
	std::optional< ClusterID > cluster {};
};

runtime::Task< std::vector< ServiceInfo > > listServices( db::DBContext& db );

Json::Value servicesDict( std::span< const ServiceInfo > services );

Json::Value servicesList( std::span< const ServiceInfo > services );

Json::Value servicesOfType( std::span< const ServiceInfo > services, std::size_t type );

[[nodiscard]] std::string encodeServiceKey( std::string_view identifier );

[[nodiscard]] std::string tagDomainServiceKey( TagDomainID tag_domain_id );

[[nodiscard]] std::string fileClusterServiceKey( ClusterID cluster_id );

[[nodiscard]] std::optional< ServiceInfo > findServiceByKey(
	std::span< const ServiceInfo > services,
	std::string_view key );

[[nodiscard]] std::optional< ServiceInfo > findServiceByName(
	std::span< const ServiceInfo > services,
	std::string_view name );

} // namespace idhan::hyapi
