#pragma once

#include <optional>

#include "JSObject.hpp"

namespace idhan::js
{

class JSPromise : public JSObject
{
	explicit JSPromise( JSValueHandle value );

  public:

	[[nodiscard]] static std::optional< JSPromise > tryFromValue( JSValueHandle value );
	[[nodiscard]] static std::expected< JSPromise, JSException > fromValue( JSValueHandle value );
	[[nodiscard]] JSPromiseStateEnum state() const;
	[[nodiscard]] std::optional< JSValueHandle > settledValue() const;
};

} // namespace idhan::js
