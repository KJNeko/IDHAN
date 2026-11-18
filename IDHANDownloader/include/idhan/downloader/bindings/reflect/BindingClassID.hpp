#pragma once

#include <mutex>

#include "quickjs.h"

namespace idhan::js
{

template < typename T >
struct BindingClassID
{
	inline static JSClassID class_id {};
	inline static std::once_flag registration {};
};

} // namespace idhan::js
