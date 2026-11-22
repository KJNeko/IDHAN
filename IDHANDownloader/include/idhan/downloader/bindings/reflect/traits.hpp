#pragma once

#include <cstddef>
#include <memory>
#include <meta>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <folly/coro/Task.h>

#include "GetSet.hpp"
#include "Method.hpp"
#include "helpers.hpp"

namespace idhan::js
{

consteval bool isSpecializationOf( const std::meta::info type, const std::meta::info templ )
{
	const auto clean { std::meta::dealias( std::meta::remove_cvref( type ) ) };

	if ( !std::meta::has_template_arguments( clean ) ) return false;

	return std::meta::template_of( clean ) == templ;
}

consteval bool isSharedPtrType( const std::meta::info type )
{
	return isSpecializationOf( type, ^^std::shared_ptr );
}

consteval bool hasBindingAnnotation( const std::meta::info member )
{
	if ( !std::meta::annotations_of_with_type( member, ^^Getter ).empty() ) return true;

	if ( !std::meta::annotations_of_with_type( member, ^^Setter ).empty() ) return true;

	return !std::meta::annotations_of_with_type( member, ^^Method ).empty();
}

//! A non-template class with at least one annotated member is wrapped as a JS object.
consteval bool isBindingClass( const std::meta::info type )
{
	const auto clean { std::meta::dealias( std::meta::remove_cvref( type ) ) };

	if ( !std::meta::is_class_type( clean ) ) return false;

	if ( std::meta::has_template_arguments( clean ) ) return false;

	if ( !std::meta::is_complete_type( clean ) ) return false;

	for ( const auto member : getPublicMembers( clean ) )
	{
		if ( hasBindingAnnotation( member ) ) return true;
	}

	return false;
}

consteval auto getBindingBases( const std::meta::info type )
{
	std::vector< std::meta::info > bases;

	for ( const auto base : std::meta::bases_of( type, std::meta::access_context::current() ) )
	{
		const auto base_type { std::meta::type_of( base ) };

		if ( isBindingClass( base_type ) ) bases.push_back( base_type );
	}

	return std::define_static_array( bases );
}

consteval bool isCoroutineType( const std::meta::info type )
{
	return isSpecializationOf( type, ^^folly::coro::Task );
}

consteval bool hasReferenceParameter( const std::meta::info function )
{
	for ( const auto parameter : std::meta::parameters_of( function ) )
	{
		if ( std::meta::is_reference_type( std::meta::type_of( parameter ) ) ) return true;
	}

	return false;
}

//! Empty when the type can be bound; otherwise names the type and why it cannot.
consteval std::string_view bindingClassProblem( const std::meta::info type )
{
	const auto clean { std::meta::dealias( std::meta::remove_cvref( type ) ) };
	const std::string name { std::meta::display_string_of( clean ) };

	if ( !std::meta::is_class_type( clean ) )
	{
		return std::define_static_string( name + " is not a class, so it cannot be bound as a JS object." );
	}

	if ( !std::meta::is_complete_type( clean ) )
	{
		return std::define_static_string(
			name
		    + " is only declared, not defined, at this point. Binding it as a JS object needs the full "
		      "class definition, with at least one Getter, Setter or Method member." );
	}

	if ( std::meta::has_template_arguments( clean ) )
	{
		return std::define_static_string(
			name + " is a template specialization; only non-template classes are bound as JS objects." );
	}

	if ( !isBindingClass( clean ) )
	{
		return std::define_static_string(
			name + " has no Getter, Setter or Method members, so it is not a bound JS class." );
	}

	return {};
}

consteval bool isGetterDataMember( const std::meta::info member )
{
	if ( !std::meta::is_nonstatic_data_member( member ) ) return false;

	return !std::meta::annotations_of_with_type( member, ^^Getter ).empty();
}

//! Data-member getters holding a bound object return the same wrapper on every read.
consteval bool isCachedMember( const std::meta::info member )
{
	if ( !isGetterDataMember( member ) ) return false;

	return isSharedPtrType( std::meta::type_of( member ) );
}

consteval auto cachedMembers( const std::meta::info type )
{
	std::vector< std::meta::info > members;

	for ( const auto member : getPublicMembers( type ) )
	{
		if ( isCachedMember( member ) ) members.push_back( member );
	}

	return std::define_static_array( members );
}

//! Returns the member count when the member is not cached.
consteval std::size_t cachedMemberIndex( const std::meta::info type, const std::meta::info member )
{
	const auto members { cachedMembers( type ) };

	for ( std::size_t index {}; index < members.size(); ++index )
	{
		if ( members[ index ] == member ) return index;
	}

	return members.size();
}

} // namespace idhan::js
