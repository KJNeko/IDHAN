#include "ParserInstance.hpp"

#include <spdlog/spdlog.h>

#include <stdexcept>
#include <utility>

#include "bindings/installBindings.hpp"
#include "handles/JSFunc.hpp"

namespace idhan::js
{

JSModule::JSModule( JSValueHandle module, JSObject exports ) :
  m_module( std::move( module ) ),
  m_namespace( std::move( exports ) )
{}

std::expected< JSModule, JSException > JSModule::load( JSValueHandle module )
{
	const auto& context { module.context() };

	if ( !context ) return std::unexpected { JSException { "Module requires a context" } };

	if ( JS_VALUE_GET_TAG( module.get() ) != JS_TAG_MODULE )
	{
		return std::unexpected { JSException::typeError( context, "Expected a compiled JavaScript module" ) };
	}

	auto* ctx { context.get() };

	if ( JS_ResolveModule( ctx, module.get() ) < 0 )
	{
		return std::unexpected { JSException::take( context, "Failed to resolve module" ) };
	}

	JSValueHandle evaluation { context, JS_EvalFunction( ctx, module.dupValue() ) };

	if ( evaluation.isException() )
	{
		return std::unexpected { JSException::take( context, "Failed to evaluate module" ) };
	}

	auto promise { JSPromise::tryFromValue( std::move( evaluation ) ) };

	if ( promise )
	{
		const auto state { promise->state() };

		if ( state == JS_PROMISE_PENDING )
		{
			return std::unexpected { JSException { "Asynchronous module initialization is unsupported" } };
		}

		if ( state == JS_PROMISE_REJECTED )
		{
			return std::unexpected { JSException {
				std::move( *promise->settledValue() ), "Module initialization rejected" } };
		}
	}

	auto* definition { static_cast< JSModuleDef* >( JS_VALUE_GET_PTR( module.get() ) ) };
	auto namespace_e { JSObject::fromValue( JSValueHandle { context, JS_GetModuleNamespace( ctx, definition ) } ) };

	if ( !namespace_e.has_value() ) return std::unexpected { std::move( namespace_e.error() ) };

	return JSModule { std::move( module ), std::move( *namespace_e ) };
}

std::expected< JSValueHandle, JSException > JSModule::getExport( const char* name ) const
{
	auto value_e { findExport( name ) };

	if ( !value_e.has_value() ) return value_e;

	const auto& value { *value_e };

	if ( value.isUndefined() ) return std::unexpected { JSException { "Missing module export" } };

	return value_e;
}

std::expected< JSValueHandle, JSException > JSModule::findExport( const char* name ) const
{
	return m_namespace.getProperty( name );
}

} // namespace idhan::js

std::expected< idhan::js::JSValueHandle, idhan::js::JSException > ParserInstance::loadBytecode() const
{
	spdlog::trace( "Loading parser bytecode for {}", m_script->filename() );
	const auto bytecode { m_script->bytecode() };

	idhan::js::JSValueHandle ret {
		m_runtime, JS_ReadObject( m_runtime->context(), bytecode.data(), bytecode.size(), JS_READ_OBJ_BYTECODE )
	};

	if ( ret.isException() )
	{
		return std::unexpected {
			idhan::js::JSException::take( m_runtime->sharedContext(), "Failed to load compiled parser bytecode" )
		};
	}

	return ret;
}

ParserInstance::ParserInstance(
	const std::shared_ptr< CompiledScript >& script,
	std::shared_ptr< idhan::js::IDHANJSRuntime > runtime,
	idhan::js::UrlStateLookup lookup ) :
  m_script( script ),
  m_runtime( idhan::js::requireJS( idhan::js::installBindings( std::move( runtime ), std::move( lookup ) ) ) ),
  m_module( idhan::js::requireJS( loadBytecode().and_then( idhan::js::JSModule::load ) ) )
{}

ParserManifest ParserInstance::manifest()
{
	auto parser_class_value { idhan::js::requireJS( m_module.getExport( "default" ) ) };

	if ( !parser_class_value.isFunction() )
	{
		throw std::runtime_error( "Expected a default-exported parser class" );
	}

	const auto parser_class { idhan::js::requireJS( idhan::js::JSFunc::fromValue( std::move( parser_class_value ) ) ) };
	const auto metadata { idhan::js::requireJS( parser_class.getProperty( "metadata" ) ) };

	if ( metadata.isUndefined() || metadata.isNull() )
	{
		throw std::runtime_error( "Parser manifest is missing: expected default.metadata" );
	}

	if ( !metadata.isObject() || idhan::js::requireJS( metadata.isArray() ) )
	{
		throw std::runtime_error( "Parser manifest must be an object" );
	}

	idhan::js::JSValueHandle json { idhan::js::requireJS( metadata.stringifyJson() ) };

	if ( json.isException() || !json.isString() )
	{
		throw std::runtime_error( "Failed to serialize parser manifest" );
	}

	const auto text { idhan::js::requireJS( json.toString() ) };
	simdjson::dom::parser parser {};
	simdjson::dom::element root {};
	const auto error { parser.parse( text ).get( root ) };
	if ( error )
	{
		throw std::runtime_error( simdjson::error_message( error ) );
	}

	return ParserManifest { root };
}

std::vector< URLClass > ParserInstance::urlClasses() const
{
	const auto classes { idhan::js::requireJS( m_module.getExport( "urlClasses" ) ) };
	if ( !idhan::js::requireJS( classes.isArray() ) )
	{
		throw std::runtime_error( "urlClasses export must be an array" );
	}

	const auto json { idhan::js::requireJS( classes.stringifyJson() ) };
	if ( json.isException() || !json.isString() )
	{
		throw std::runtime_error( "Failed to serialize URL classes" );
	}

	const auto text { idhan::js::requireJS( json.toString() ) };
	simdjson::dom::parser parser {};
	simdjson::dom::element root {};
	const auto error { parser.parse( text ).get( root ) };
	if ( error )
	{
		throw std::runtime_error( simdjson::error_message( error ) );
	}

	simdjson::dom::array values {};
	if ( root.get_array().get( values ) )
	{
		throw std::runtime_error( "URL classes must be an array" );
	}

	std::vector< URLClass > result {};
	for ( const auto value : values )
	{
		result.emplace_back( value );
	}

	return result;
}

bool ParserInstance::hasManifest() const
{
	auto parser_class_value { idhan::js::requireJS( m_module.findExport( "default" ) ) };
	if ( parser_class_value.isUndefined() || parser_class_value.isNull() )
	{
		return false;
	}

	const auto parser_class {
		idhan::js::requireJS( idhan::js::JSObject::fromValue( std::move( parser_class_value ) ) )
	};
	const auto metadata { idhan::js::requireJS( parser_class.getProperty( "metadata" ) ) };
	return !metadata.isUndefined() && !metadata.isNull();
}

bool ParserInstance::hasUrlClass() const
{
	const auto urlClasses { idhan::js::requireJS( m_module.findExport( "urlClasses" ) ) };
	return !urlClasses.isUndefined() && !urlClasses.isNull();
}

bool ParserInstance::hasEntry( const char* entry ) const
{
	return idhan::js::requireJS( m_module.findExport( entry ) ).isFunction();
}

std::expected< idhan::js::JSValueHandle, idhan::js::JSException > ParserInstance::invoke(
	const char* entry,
	const idhan::js::JSObject& input,
	const idhan::js::JSObject& host ) const
{
	if ( input.context().get() != m_runtime->context() || host.context().get() != m_runtime->context() )
		return std::unexpected { idhan::js::JSException { "Parser arguments must belong to its runtime" } };

	return m_module.getExport( entry )
	    .and_then( idhan::js::JSFunc::fromValue )
	    .and_then(
			[ &input, &host ]( const idhan::js::JSFunc& function )
			{
				JSValueConst arguments[] { input.get(), host.get() };
				return function.call( 2, arguments );
			} );
}
