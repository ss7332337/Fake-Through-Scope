#pragma once

#include <cstddef>
#include <string_view>

namespace FTS::Foundation
{
	[[nodiscard]] constexpr char ToLowerAscii(char c) noexcept
	{
		return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
	}

	[[nodiscard]] constexpr bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept
	{
		if (a.size() != b.size()) {
			return false;
		}
		for (std::size_t i = 0; i < a.size(); ++i) {
			if (ToLowerAscii(a[i]) != ToLowerAscii(b[i])) {
				return false;
			}
		}
		return true;
	}

	[[nodiscard]] constexpr bool ContainsIgnoreCase(std::string_view haystack, std::string_view needle) noexcept
	{
		if (needle.empty() || haystack.size() < needle.size()) {
			return false;
		}
		for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
			bool match = true;
			for (std::size_t j = 0; j < needle.size(); ++j) {
				if (ToLowerAscii(haystack[i + j]) != ToLowerAscii(needle[j])) {
					match = false;
					break;
				}
			}
			if (match) {
				return true;
			}
		}
		return false;
	}
}
