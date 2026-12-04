#pragma once

#include "JSFunc.hpp"

namespace idhan::js
{

class JSMethod
{
	JSValueHandle m_receiver;
	JSFunc m_function;

	JSMethod( JSValueHandle receiver, JSFunc function );

  public:

	[[nodiscard]] static std::expected< JSMethod, JSException > bind( JSValueHandle receiver, JSValueHandle function );
	[[nodiscard]] const JSValueHandle& receiver() const noexcept;
	[[nodiscard]] const JSFunc& function() const noexcept;
	[[nodiscard]] std::expected< JSValueHandle, JSException > call( int argc = 0, JSValueConst* argv = nullptr ) const;
};

} // namespace idhan::js
