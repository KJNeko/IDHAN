#include "JsonBridge.hpp"

#include <memory>
#include <stdexcept>
#include <string>

#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::downloader
{

Json::Value jsonFromJS( const js::JSValueHandle& value )
{
	const auto json { js::requireJS( value.stringifyJson() ) };
	if ( json.isUndefined() ) return Json::Value {};

	const auto text { js::requireJS( json.toString() ) };
	Json::CharReaderBuilder builder {};
	const std::unique_ptr< Json::CharReader > reader { builder.newCharReader() };
	Json::Value parsed {};
	std::string errors {};
	if ( !reader->parse( text.data(), text.data() + text.size(), &parsed, &errors ) )
		throw std::invalid_argument { "Value is not JSON: " + errors };

	return parsed;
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
