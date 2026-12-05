#include "Config.hpp"

#include <cstdint>
#include <ranges>

#include "logging/log.hpp"

namespace idhan::config
{

inline static std::string user_config_path { "" };
inline static std::unordered_map< std::pair< std::string, std::string >, std::string > CLI_CONFIG {};

void addCLIConfig( const std::string_view group, const std::string_view name, const std::string_view value )
{
	CLI_CONFIG.insert_or_assign( std::pair< std::string, std::string >( group, name ), std::string { value } );
}

const char* getCLIConfig( const std::string_view group, const std::string_view name )
{
	const auto itter { CLI_CONFIG.find( std::pair< std::string, std::string >( group, name ) ) };

	if ( itter == CLI_CONFIG.end() ) return nullptr;

	return itter->second.c_str();
}

std::string_view getUserConfigPath()
{
	return user_config_path;
}

void setLocation( std::filesystem::path path )
{
	user_config_path = path;
}

std::filesystem::path getLogPath()
{
	const std::string log_directory { config::getSilentDefault< std::string >( "logging", "path", "./log" ) };

	if ( !std::filesystem::exists( log_directory ) )
	{
		std::filesystem::create_directories( log_directory );
	}

	return log_directory;
}

std::size_t subscriptionMaxRunning()
{
	constexpr std::int64_t default_max_running { 4 };
	const auto max_running { get< std::int64_t >( "subscriptions", "max_running", default_max_running ) };
	if ( max_running < 1 || max_running > 100 )
	{
		log::warn( "subscriptions.max_running must be between 1 and 100; using {}", default_max_running );
		return default_max_running;
	}

	return static_cast< std::size_t >( max_running );
}

std::chrono::days subscriptionDeadAfter()
{
	constexpr std::int64_t default_dead_after_days { 365 };
	const auto dead_after_days { get< std::int64_t >( "subscriptions", "dead_after_days", default_dead_after_days ) };
	if ( dead_after_days < 1 || dead_after_days > 36500 )
	{
		log::warn( "subscriptions.dead_after_days must be between 1 and 36500; using {}", default_dead_after_days );
		return std::chrono::days { default_dead_after_days };
	}

	return std::chrono::days { dead_after_days };
}

} // namespace idhan::config
