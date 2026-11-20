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

} // namespace idhan::js
