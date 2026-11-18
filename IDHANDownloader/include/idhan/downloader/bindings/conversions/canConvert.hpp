#pragma once
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
bool canConvert( JSValueConst* argv );

template <>
inline bool canConvert< std::string >( JSValueConst* argv )
{
	return JS_IsString( *argv );
}

template <>
inline bool canConvert< std::optional< std::string > >( JSValueConst* argv )
{
	return JS_IsUndefined( *argv ) || canConvert< std::string >( argv );
}

} // namespace idhan::js
