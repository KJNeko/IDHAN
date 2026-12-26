#include "JsonBridge.hpp"

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::downloader
{

static Json::Value parseJson( const std::string_view text )
{
	Json::CharReaderBuilder builder {};
	const std::unique_ptr< Json::CharReader > reader { builder.newCharReader() };
	Json::Value parsed {};
	std::string errors {};
	if ( !reader->parse( text.data(), text.data() + text.size(), &parsed, &errors ) )
		throw std::invalid_argument { "Value is not JSON: " + errors };

	return parsed;
}

Json::Value jsonFromJS( const js::JSValueHandle& value )
{
	const auto json { js::requireJS( value.stringifyJson() ) };
	if ( json.isUndefined() ) return Json::Value {};

	return parseJson( js::requireJS( json.toString() ) );
}

js::JSValueHandle jsonToJS( const std::shared_ptr< JSContext >& context, const Json::Value& value )
{
	Json::StreamWriterBuilder builder {};
	builder[ "indentation" ] = "";
	const auto text { Json::writeString( builder, value ) };
	js::JSValueHandle parsed { context, JS_ParseJSON( context.get(), text.c_str(), text.size(), "<json>" ) };
	if ( parsed.isException() ) throw std::runtime_error { js::JSException::take( context ).describe() };

	return parsed;
}

} // namespace idhan::downloader
