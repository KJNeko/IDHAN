#pragma once

#include <memory>

#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::downloader
{

class FollowState;

class FollowAwaitable
{
	std::shared_ptr< FollowState > m_state;

  public:

	explicit FollowAwaitable( std::shared_ptr< FollowState > state );

	[[= js::Method( "then" )]] js::JSValueHandle then( js::JSValueHandle resolve, js::JSValueHandle reject ) const;
};

} // namespace idhan::downloader
