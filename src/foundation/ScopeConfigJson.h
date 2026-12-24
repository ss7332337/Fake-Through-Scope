#pragma once

#include "foundation/ScopeConfig.h"
#include <string>
#include <string_view>

namespace FTS::Foundation
{
	struct ParseResult
	{
		bool ok{ false };
		std::string error;
	};

	// Non-throwing defensive JSON deserializers/serializers (supports both v2 ESP-free and v1 legacy FTS_* formats).
	[[nodiscard]] ParseResult ParseScopeConfigJson(std::string_view jsonText, ScopeConfig& outConfig) noexcept;
	[[nodiscard]] std::string SerializeScopeConfigJson(const ScopeConfig& config);

	[[nodiscard]] ParseResult ParseGlobalConfigJson(std::string_view jsonText, GlobalConfig& outConfig) noexcept;
	[[nodiscard]] std::string SerializeGlobalConfigJson(const GlobalConfig& config);
}
