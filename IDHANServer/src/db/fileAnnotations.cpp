#include "fileAnnotations.hpp"

#include <utility>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task<> replaceFileAnnotations(
	DBContext& db,
	const RecordID record,
	std::string post_url,
	const Json::Value& annotations )
{
	DBBindings bindings;
	bindings.bind( record );
	bindings.bind( std::move( post_url ) );
	bindings.bind( Json::writeString( Json::StreamWriterBuilder {}, annotations ) );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				WITH removed AS (
				    DELETE FROM file_annotations
				    WHERE record_id = $1
				      AND url_id = (SELECT url_id FROM urls WHERE url = $2)
				)
				INSERT INTO file_annotations (record_id, url_id, top_left_x, top_left_y, width, height, text)
				SELECT $1, (SELECT url_id FROM urls WHERE url = $2), top_left_x, top_left_y, width, height, text
				FROM jsonb_to_recordset($3::jsonb)
				    AS given (top_left_x integer, top_left_y integer, width integer, height integer, text text)
			)SQL",
			std::move( bindings ) )
		.result();
}

} // namespace idhan::db
