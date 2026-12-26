#pragma once

#include <atomic>
#include <mutex>

#include "quickjs.h"

namespace idhan::js
{

//! Class IDs are process-wide; each runtime registers its own class definition under the same ID.
template < typename T >
struct BindingClassID
{
	inline static std::atomic< JSClassID > class_id {};
	inline static std::once_flag registration {};
};

template < typename T >
JSClassID allocateBindingClassID()
{
	std::call_once(
		BindingClassID< T >::registration,
		[]
		{
			JSClassID allocated {};
			JS_NewClassID( &allocated );
			BindingClassID< T >::class_id.store( allocated );
		} );

	return BindingClassID< T >::class_id.load();
}

} // namespace idhan::js
