#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace premade
{

class BpeTokenizer
{
	struct Merge
	{
		std::int32_t m_rank { 0 };
		std::int32_t m_result { 0 };
	};

	std::unordered_map< std::string, std::int32_t > m_vocab {};
	std::vector< std::string > m_tokens {};

	std::unordered_map< std::uint64_t, Merge > m_merges {};

	std::array< std::int32_t, 256 > m_byte_tokens {};

	bool m_byte_fallback { true };
	std::int32_t m_unk_id { -1 };
	std::int32_t m_eos_id { -1 };
	std::int32_t m_pad_id { 0 };
	std::size_t m_context_length { 64 };

	[[nodiscard]] std::vector< std::int32_t > applyMerges( std::string_view normalised ) const;

  public:

	BpeTokenizer() = default;

	[[nodiscard]] static std::expected< BpeTokenizer, std::string > load(
		const std::filesystem::path& tokenizer_path,
		std::size_t context_length );

	[[nodiscard]] std::size_t contextLength() const { return m_context_length; }

	[[nodiscard]] std::vector< std::int64_t > encode( std::string_view text ) const;

};

} // namespace premade
