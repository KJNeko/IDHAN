#pragma once

#include <span>

#include "idhan/runtime/Task.hpp"
#include "urls/UrlNormalization.hpp"

namespace idhan::db
{
class DBContext;

//! Stores each URL's class type over its current one. URLs with an unknown type are left as they are.
[[nodiscard]] runtime::Task<> applyUrlTypes( DBContext& db, std::span< const helpers::CanonicalUrl > urls );

} // namespace idhan::db
