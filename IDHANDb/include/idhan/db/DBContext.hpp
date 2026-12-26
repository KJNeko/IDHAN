#pragma once
#include <folly/Executor.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "DBPool.hpp"
#include "DBTransaction.hpp"
#include "IDHANDB.hpp"

namespace idhan::db
{

struct VacuumProgress
{
	std::size_t total {};
	std::size_t completed {};
	std::string current_table {};
	std::vector< std::string > failures {};
};

class DBContext
{
	DBConfig m_config;
	folly::Executor::KeepAlive<> m_application_executor;
	std::shared_ptr< DBReactor > m_reactor;
	std::shared_ptr< DBPool > m_pool;

	static inline DBContext* s_instance { nullptr };

  public:

	DBContext( DBConfig, folly::Executor::KeepAlive<> application_executor );
	~DBContext();
	DBContext( const DBContext& ) = delete;
	DBContext& operator=( const DBContext& ) = delete;

	[[nodiscard]] static DBContext& instance();

	[[nodiscard]] runtime::Task<> start();
	[[nodiscard]] DBTask query( std::string sql, DBBindings = {}, QueryOptions = {} );
	[[nodiscard]] runtime::Task< DBTransaction > transaction();
	[[nodiscard]] std::vector< ConnectionStats > stats() const;
	[[nodiscard]] runtime::Task<> vacuumAnalyze( std::function< void( const VacuumProgress& ) > report );
	[[nodiscard]] runtime::Task<> drain();
};
} // namespace idhan::db
