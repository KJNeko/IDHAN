#include "File.hpp"

#include <utility>

#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::js
{

std::shared_ptr< Blob > Blob::bindingReceiver( JSContext* context, JSValueConst value )
{
	const auto* file { bindingHandle< File >( value ) };
	if ( file ) return file->m_instance;

	const auto* blob { bindingHandle< Blob >( context, value ) };
	if ( !blob ) return {};

	return blob->m_instance;
}

File::File( FileIOUring file, std::string name, std::string type, const std::int64_t last_modified ) :
  Blob( std::move( file ), std::move( type ) ),
  m_name( std::move( name ) ),
  m_last_modified( last_modified )
{}

} // namespace idhan::js
