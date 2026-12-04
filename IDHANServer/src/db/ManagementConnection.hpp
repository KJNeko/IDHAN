#pragma once

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Weffc++"
#pragma GCC diagnostic ignored "-Wuseless-cast"
#pragma GCC diagnostic ignored "-Wswitch-enum"
#include <pqxx/pqxx>
#pragma GCC diagnostic pop

#include <string>

namespace idhan
{

struct ConnectionArguments;

class ManagementConnection
{
	pqxx::connection connection;

  public:

	ManagementConnection( const ConnectionArguments& arguments );
	void acquireDownloaderLock( const std::string& schema );
};

} // namespace idhan
