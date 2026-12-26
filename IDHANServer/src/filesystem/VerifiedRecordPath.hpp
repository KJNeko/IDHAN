#pragma once

#include "IDHANTypes.hpp"
#include "clusters/ClusterAccess.hpp"
#include "idhan/SHA256.hpp"

namespace idhan::filesystem
{
class VerifiedRecordPath
{
	ClusterAccess m_cluster;
	std::filesystem::path m_relative;
	ClusterID m_cluster_id;
	SHA256 m_hash;

  public:

	VerifiedRecordPath(
		ClusterAccess cluster,
		std::filesystem::path relative,
		const ClusterID cluster_id,
		const SHA256& hash ) :
	  m_cluster( std::move( cluster ) ),
	  m_relative( std::move( relative ) ),
	  m_cluster_id( cluster_id ),
	  m_hash( hash )
	{}

	[[nodiscard]] std::filesystem::path path() const { return m_cluster.root() / m_relative; }

	[[nodiscard]] std::expected< void, std::string > verifySync() const { return m_cluster.verifySync(); }

	[[nodiscard]] runtime::Task< int > close() { return m_cluster.close(); }

	[[nodiscard]] ClusterID clusterId() const { return m_cluster_id; }

	[[nodiscard]] const SHA256& hash() const { return m_hash; }

	//! Borrowed access remains valid only while this verified path is alive and has not been moved.
	[[nodiscard]] const ClusterAccess& cluster() const { return m_cluster; }
};
} // namespace idhan::filesystem
