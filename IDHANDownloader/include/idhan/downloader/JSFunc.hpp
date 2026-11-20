#pragma once
#include "JSReturn.hpp"

namespace idhan::js
{

struct JSFunc
{
	JSReturn m_handle;

	JSFunc() = delete;
	JSFunc( JSReturn handle );
	JSFunc( JSContext* ctx, JSValue handle );

	JSReturn call( int argc = 0, JSValue* argv = nullptr ) const;
};

struct JSMethod
{
	JSReturn m_this_handle;
	JSReturn m_handle;

	JSMethod() = delete;
	JSMethod( JSReturn this_handle, JSReturn handle );
	JSMethod( JSContext* ctx, JSValue this_handle, JSValue method );

	JSReturn call( int argc = 0, JSValue* argv = nullptr ) const;
};

} // namespace idhan::js
