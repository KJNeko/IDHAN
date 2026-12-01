#include "ParserScript.hpp"

#include <spdlog/spdlog.h>

#include <fstream>
#include <stdexcept>
#include <utility>

#include "ParserInstance.hpp"
#include "idhan/formatBytes.hpp"

static std::vector< std::uint8_t > compileModule( const std::string& filename, const std::string& source )
{
	const auto runtime { std::make_shared< idhan::js::IDHANJSRuntime >() };
	const auto context { runtime->sharedContext() };
	const idhan::js::JSValueHandle value {
		context,
		JS_Eval(
			context.get(),
			source.c_str(),
			source.size(),
			filename.c_str(),
			JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY )
	};
	if ( value.isException() )
		throw std::runtime_error { idhan::js::JSException::take( context, "Failed to compile script" ).describe() };

	std::size_t size {};
	const auto free_bytes { [ &context ]( std::uint8_t* bytes ) { js_free( context.get(), bytes ); } };
	const std::unique_ptr< std::uint8_t, decltype( free_bytes ) > bytes {
		JS_WriteObject( context.get(), &size, value.get(), JS_WRITE_OBJ_BYTECODE ), free_bytes
	};
	if ( !bytes )
		throw std::runtime_error {
			idhan::js::JSException::take( context, "Failed to write parser bytecode" ).describe()
		};

	if ( size == 0 ) throw std::runtime_error { "Compiled parser bytecode is empty" };

	return std::vector< std::uint8_t >( bytes.get(), bytes.get() + size );
}

ParserScript::ParserScript( std::string file_name, std::string script ) :
  m_filename( std::move( file_name ) ),
  m_bytecode( compileModule( m_filename, script ) )
{
	spdlog::info(
		"Loaded script {} with size {} ({} compiled)",
		m_filename,
		idhan::formatBytes( script.size() ),
		idhan::formatBytes( m_bytecode.size() ) );
}

std::shared_ptr< ParserInstance > ParserScript::createInstance() const
{
	return createInstance( std::make_shared< idhan::js::IDHANJSRuntime >(), {} );
}

std::shared_ptr< ParserInstance > ParserScript::createInstance(
	std::shared_ptr< idhan::js::IDHANJSRuntime > runtime,
	idhan::js::UrlStateLookup lookup ) const
{
	return std::shared_ptr< ParserInstance > { new ParserInstance( *this, std::move( runtime ), std::move( lookup ) ) };
}

std::shared_ptr< ParserScript > readScript( const std::filesystem::path& path )
{
	std::ifstream input { path, std::ios::binary | std::ios::ate };
	if ( !input ) throw std::runtime_error { "Failed to open parser file: " + path.string() };

	const std::streamoff size { input.tellg() };
	if ( size < 0 ) throw std::runtime_error { "Failed to determine parser file size: " + path.string() };

	input.seekg( 0, std::ios::beg );
	if ( !input ) throw std::runtime_error { "Failed to seek parser file: " + path.string() };

	std::string source( static_cast< std::string::size_type >( size ), '\0' );
	input.read( source.data(), size );
	if ( !input ) throw std::runtime_error { "Failed to read parser file: " + path.string() };

	return std::make_shared< ParserScript >( path.filename().string(), std::move( source ) );
}
