#include "ModuleLibrary.hpp"

#include <dlfcn.h>
#include <format>
#include <utility>

#include "ModuleInterface.hpp"

namespace idhan::runner
{

using GetModulesFunc = std::vector< std::shared_ptr< IDHANModule > > ( * )( ModuleCallbacks );

[[nodiscard]] std::string dlError()
{
	const char* const message { ::dlerror() };
	return message != nullptr ? std::string { message } : std::string { "unknown dynamic loader error" };
}

ModuleLibrary::~ModuleLibrary()
{
	m_modules.clear();

	if ( m_deinit != nullptr ) m_deinit();
	if ( m_handle != nullptr ) ::dlclose( m_handle );
}

ModuleLibrary::ModuleLibrary( ModuleLibrary&& other ) noexcept :
  m_handle( std::exchange( other.m_handle, nullptr ) ),
  m_deinit( std::exchange( other.m_deinit, nullptr ) ),
  m_modules( std::move( other.m_modules ) )
{
	other.m_modules.clear();
}

ModuleLibrary& ModuleLibrary::operator=( ModuleLibrary&& other ) noexcept
{
	if ( this != &other )
	{
		m_modules.clear();
		if ( m_deinit != nullptr ) m_deinit();
		if ( m_handle != nullptr ) ::dlclose( m_handle );

		m_handle = std::exchange( other.m_handle, nullptr );
		m_deinit = std::exchange( other.m_deinit, nullptr );
		m_modules = std::move( other.m_modules );
		other.m_modules.clear();
	}

	return *this;
}

std::expected< ModuleLibrary, std::string > ModuleLibrary::load(
	const std::filesystem::path& path,
	ModuleCallbacks callbacks,
	const bool run_init )
{
	::dlerror();

	void* const handle { ::dlopen( path.c_str(), RTLD_NOW | RTLD_LOCAL ) };
	if ( handle == nullptr )
		return std::unexpected( std::format( "dlopen of {} failed: {}", path.string(), dlError() ) );

	ModuleLibrary library {};
	library.m_handle = handle;

	::dlerror();
	auto* const get_modules_func { reinterpret_cast< void* ( * )() >( ::dlsym( handle, "getModulesFunc" ) ) };
	if ( get_modules_func == nullptr )
		return std::unexpected( std::format( "{} does not export getModulesFunc: {}", path.string(), dlError() ) );

	auto* const init_func { reinterpret_cast< void ( * )() >( ::dlsym( handle, "init" ) ) };
	auto* const deinit_func { reinterpret_cast< void ( * )() >( ::dlsym( handle, "deinit" ) ) };

	// Catch exceptions while the library is still mapped. Even the exception's destructor
	// may live in the plugin.
	try
	{
		if ( run_init )
		{
			if ( init_func != nullptr ) init_func();
			library.m_deinit = deinit_func;
		}

		auto* const factory { reinterpret_cast< GetModulesFunc >( get_modules_func() ) };
		if ( factory == nullptr )
			return std::unexpected( std::format( "{} returned a null module factory", path.string() ) );

		library.m_modules = factory( std::move( callbacks ) );
		if ( library.m_modules.empty() )
			return std::unexpected( std::format( "{} exports no modules", path.string() ) );

		for ( std::size_t i = 0; i < library.size(); ++i )
		{
			const auto& module { library.m_modules[ i ] };
			if ( !module )
				return std::unexpected( std::format( "{} returned a null module at index {}", path.string(), i ) );
			if ( !matchesInterface( *module ) )
				return std::unexpected(
					std::format( "{} returned an invalid interface at index {}", path.string(), i ) );
		}
	}
	catch ( const std::exception& error )
	{
		return std::unexpected( std::format( "Loading {} failed: {}", path.string(), error.what() ) );
	}
	catch ( ... )
	{
		return std::unexpected( std::format( "Loading {} failed with an unknown exception", path.string() ) );
	}

	return library;
}

std::shared_ptr< IDHANModule > ModuleLibrary::at( const std::size_t index ) const
{
	if ( index >= m_modules.size() ) return nullptr;
	return m_modules[ index ];
}

std::vector< ipc::ManifestEntry > ModuleLibrary::manifest() const
{
	std::vector< ipc::ManifestEntry > entries {};
	entries.reserve( m_modules.size() );

	for ( std::size_t index = 0; index < m_modules.size(); ++index )
	{
		const auto& module { m_modules[ index ] };

		std::string model_name {};
		std::uint32_t dimensions { 0 };
		bool supports_text { false };

		if ( ( module->type() & ModuleTypeFlags::EMBEDDING ) != 0 )
		{
			const auto embedder { std::static_pointer_cast< EmbeddingModuleI >( module ) };
			model_name = std::string { embedder->modelName() };
			dimensions = static_cast< std::uint32_t >( embedder->dimensions() );
			supports_text = embedder->supportsText();
		}

		std::vector< MimeID > phash_mimes {};
		if ( ( module->type() & ModuleTypeFlags::METADATA ) != 0 )
			phash_mimes = std::static_pointer_cast< MetadataModuleI >( module )->phashMimes();

		entries.emplace_back(
			ipc::ManifestEntry {
				.index = index,
				.name = std::string { module->name() },
				.type = module->type(),
				.version = module->version(),
				.thread_safe = module->threadSafe(),
				.single_threaded = module->singleThreaded(),
				.residency = module->residency(),
				.rss_ceiling_mb = module->rssCeilingMb(),
				.mimes = handleableMimesOf( module ),
				.model_name = std::move( model_name ),
				.dimensions = dimensions,
				.supports_text = supports_text,
				.phash_mimes = std::move( phash_mimes ) } );
	}

	return entries;
}

void ModuleLibrary::startup()
{
	for ( const auto& module : m_modules ) module->startup();
}

void ModuleLibrary::reclaim()
{
	for ( const auto& module : m_modules ) module->restart();
}

void ModuleLibrary::shutdown()
{
	for ( const auto& module : m_modules ) module->shutdown();
}

std::vector< MimeID > handleableMimesOf( const std::shared_ptr< IDHANModule >& module )
{
	const auto type { module->type() };

	if ( ( type & ModuleTypeFlags::METADATA ) != 0 )
		return std::static_pointer_cast< MetadataModuleI >( module )->handleableMimes();
	if ( ( type & ModuleTypeFlags::THUMBNAILER ) != 0 )
		return std::static_pointer_cast< ThumbnailerModuleI >( module )->handleableMimes();
	if ( ( type & ModuleTypeFlags::GENERATOR ) != 0 )
		return std::static_pointer_cast< GeneratorModuleI >( module )->handleableMimes();
	if ( ( type & ModuleTypeFlags::MIME_PARSE ) != 0 )
		return std::static_pointer_cast< MimeModuleI >( module )->handleableMimes();

	return {};
}

} // namespace idhan::runner
