#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

struct ParserOAuth
{
	using Fields = std::vector< std::pair< std::string, std::string > >;

	struct TimestampSignature
	{
		std::string time_header;
		std::string hash_header;
		std::string salt;
	};

	struct Authorization
	{
		std::string url;
		std::string redirect_uri;
		Fields parameters;
		Fields exchange_parameters;
		Fields exchange_headers;
		bool send_state { true };
		bool send_redirect_uri { true };
		bool send_client_id { true };
	};

	std::string token_url;
	std::string credentials_host;
	std::string default_client_id {};
	std::string default_client_secret {};
	std::optional< std::string > setup_instructions;
	Fields headers;
	Fields token_parameters;
	std::optional< std::string > response_key;
	std::optional< TimestampSignature > md5_timestamp {};
	std::optional< Authorization > authorization {};
	bool enabled_by_default {};
};
