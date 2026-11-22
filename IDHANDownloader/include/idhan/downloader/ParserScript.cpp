#include "ParserScript.hpp"

#include <spdlog/spdlog.h>

#include <fstream>
#include <stdexcept>
#include <utility>

#include "ParserInstance.hpp"

std::shared_ptr< ParserInstance > CompiledScript::createInstance()
{
	return createInstance( std::make_shared< idhan::js::IDHANJSRuntime >(), {} );
}

std::shared_ptr< ParserInstance > CompiledScript::createInstance(
	std::shared_ptr< idhan::js::IDHANJSRuntime > runtime,
	idhan::js::UrlStateLookup lookup )
{
	return std::shared_ptr< ParserInstance > {
		new ParserInstance( shared_from_this(), std::move( runtime ), std::move( lookup ) )
	};
}

std::expected< std::shared_ptr< CompiledScript >, idhan::js::JSException > ParserScript::compileModule(
	const std::shared_ptr< idhan::js::IDHANJSRuntime >& ctx ) const
{
	auto value_e { eval( ctx, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY ) };

	if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

	const auto& value { *value_e };
	std::size_t size {};
	auto free_bytes { [ &ctx ]( std::uint8_t* bytes ) { js_free( ctx->context(), bytes ); } };
	std::unique_ptr< std::uint8_t, decltype( free_bytes ) > bytes {
		JS_WriteObject( ctx->context(), &size, value.get(), JS_WRITE_OBJ_BYTECODE ), free_bytes
	};

	if ( !bytes )
	{
		return std::unexpected {
			idhan::js::JSException::take( ctx->sharedContext(), "Failed to write parser bytecode" )
		};
	}

	if ( size == 0 ) return std::unexpected { idhan::js::JSException { "Compiled parser bytecode is empty" } };

	return std::make_shared< CompiledScript >( bytes.get(), size, m_filename );
}

std::expected< idhan::js::JSValueHandle, idhan::js::JSException > ParserScript::eval(
	const std::shared_ptr< idhan::js::IDHANJSRuntime >& ctx,
	int eval_type ) const
{
	const auto result { JS_Eval( ctx->context(), m_script.c_str(), m_script.size(), m_filename.c_str(), eval_type ) };

	if ( JS_IsException( result ) )
	{
		return std::unexpected { idhan::js::JSException::take( ctx->sharedContext(), "Failed to compile script" ) };
	}

	return idhan::js::JSValueHandle { ctx, result };
}

ParserScript::ParserScript( std::string file_name, std::string script ) :
  m_filename( std::move( file_name ) ),
  m_script( std::move( script ) )
{
	std::shared_ptr< idhan::js::IDHANJSRuntime > runtime { std::make_shared< idhan::js::IDHANJSRuntime >() };
	m_compiled = idhan::js::requireJS( compileModule( runtime ) );

	spdlog::info(
		"Loaded script {} with size {} ({} compiled)", this->m_filename, m_script.size(), m_compiled->size() );
}

std::shared_ptr< ParserInstance > ParserScript::createInstance() const
{
	return m_compiled->createInstance();
}

std::shared_ptr< ParserInstance > ParserScript::createInstance(
	std::shared_ptr< idhan::js::IDHANJSRuntime > runtime,
	idhan::js::UrlStateLookup lookup ) const
{
	return m_compiled->createInstance( std::move( runtime ), std::move( lookup ) );
}

std::shared_ptr< ParserScript > readScript( const std::filesystem::path& path )
{
	//TODO: Replace with io_uring
	if ( std::ifstream ifs( path, std::ios::binary | std::ios::ate ); ifs )
	{
		const std::streamoff size { ifs.tellg() };

		std::string out( static_cast< std::string::size_type >( size ), '\0' );
		ifs.seekg( 0, std::ios::beg );

		if ( !ifs ) throw std::runtime_error( "Failed to seek parser file: " + path.string() );

		ifs.read( out.data(), size );

		if ( !ifs ) throw std::runtime_error( "Failed to read parser file: " + path.string() );

		return std::make_shared< ParserScript >( path.filename().string(), std::move( out ) );
	}
	else
	{
		spdlog::error( "Failed to load {} at pwd {}", path.string(), std::filesystem::current_path().string() );
		throw std::runtime_error( "Failed to read parser file" );
	}
}
