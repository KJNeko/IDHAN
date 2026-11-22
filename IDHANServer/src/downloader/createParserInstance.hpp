#pragma once

#include <memory>

class ParserInstance;
class ParserScript;

namespace idhan::js
{
struct JSExecutors;
}

namespace idhan::downloader
{

[[nodiscard]] std::shared_ptr< ParserInstance > createParserInstance(
	const ParserScript& script,
	js::JSExecutors executors );

} // namespace idhan::downloader
