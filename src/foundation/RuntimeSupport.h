#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace FTS::Foundation
{
	using RuntimeVersion = std::array<std::uint16_t, 4>;

	inline constexpr RuntimeVersion kRuntimeOG{ 1, 10, 163, 0 };
	inline constexpr RuntimeVersion kRuntimeNG{ 1, 10, 984, 0 };
	inline constexpr RuntimeVersion kRuntimeAE{ 1, 11, 240, 0 };

	enum class RuntimeProfile : std::uint8_t
	{
		kUnsupported = 0,
		kOG,
		kNG,
		kAE
	};

	[[nodiscard]] constexpr RuntimeProfile ClassifyRuntime(RuntimeVersion version, bool editor) noexcept
	{
		if (editor) {
			return RuntimeProfile::kUnsupported;
		}
		if (version == kRuntimeOG) {
			return RuntimeProfile::kOG;
		}
		if (version == kRuntimeNG) {
			return RuntimeProfile::kNG;
		}
		if (version == kRuntimeAE) {
			return RuntimeProfile::kAE;
		}
		return RuntimeProfile::kUnsupported;
	}

	[[nodiscard]] constexpr bool IsSupportedRuntime(RuntimeVersion version, bool editor) noexcept
	{
		return ClassifyRuntime(version, editor) != RuntimeProfile::kUnsupported;
	}

	[[nodiscard]] constexpr std::string_view RuntimeProfileName(RuntimeProfile profile) noexcept
	{
		switch (profile) {
		case RuntimeProfile::kOG:
			return "OG (1.10.163.0)";
		case RuntimeProfile::kNG:
			return "NG (1.10.984.0)";
		case RuntimeProfile::kAE:
			return "AE (1.11.240.0)";
		default:
			return "Unsupported";
		}
	}
}
