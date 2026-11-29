#pragma once

#include <memory>

#include "IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSFunc.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"
#include "ParserScript.hpp"
#include "manifest/ParserManifest.hpp"

namespace idhan::js
{

class JSModule
{
	JSValueHandle m_module;
	JSObject m_namespace;

	JSModule( JSValueHandle module, JSObject exports );

  public:

	[[nodiscard]] static std::expected< JSModule, JSException > load( JSValueHandle module );
	[[nodiscard]] std::expected< JSValueHandle, JSException > getExport( const char* name ) const;
	// Missing exports return JS_UNDEFINED.
	[[nodiscard]] std::expected< JSValueHandle, JSException > findExport( const char* name ) const;
};

} // namespace idhan::js

class ParserInstance
{
	std::shared_ptr< CompiledScript > m_script {};
	std::shared_ptr< idhan::js::IDHANJSRuntime > m_runtime;
	idhan::js::JSModule m_module;

	[[nodiscard]] std::expected< idhan::js::JSValueHandle, idhan::js::JSException > loadBytecode() const;

	ParserInstance(
		const std::shared_ptr< CompiledScript >& script,
		std::shared_ptr< idhan::js::IDHANJSRuntime > runtime,
		idhan::js::UrlStateLookup lookup );

	friend class CompiledScript;

  public:

	[[nodiscard]] std::expected< idhan::js::JSFunc, idhan::js::JSException > parserClass() const;

	[[nodiscard]] const std::shared_ptr< idhan::js::IDHANJSRuntime >& runtime() const noexcept { return m_runtime; }

	[[nodiscard]] ParserManifest manifest();
	[[nodiscard]] std::vector< URLClass > urlClasses() const;
	[[nodiscard]] bool hasManifest() const;
	[[nodiscard]] bool hasUrlClass() const;
};
