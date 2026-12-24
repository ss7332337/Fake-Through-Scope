#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <source_location>
#include <utility>

#include <REX/W32/OLE32.h>
#include <REX/W32/SHELL32.h>
#include <spdlog/spdlog.h>

#define FTS_MAKE_SOURCE_LOGGER(a_func, a_type)                            \
	template <class... Args>                                              \
	struct [[maybe_unused]] a_func                                        \
	{                                                                     \
		a_func() = delete;                                                \
		explicit a_func(                                                  \
			spdlog::format_string_t<Args...> a_fmt,                       \
			Args&&... a_args,                                             \
			std::source_location a_loc = std::source_location::current()) \
		{                                                                 \
			spdlog::log(                                                  \
				spdlog::source_loc{                                       \
					a_loc.file_name(),                                    \
					static_cast<int>(a_loc.line()),                       \
					a_loc.function_name() },                              \
				spdlog::level::a_type,                                    \
				a_fmt,                                                    \
				std::forward<Args>(a_args)...);                           \
		}                                                                 \
	};                                                                    \
	template <class... Args>                                              \
	a_func(spdlog::format_string_t<Args...>, Args&&...) -> a_func<Args...>;

namespace FTS::Compat::Log
{
	FTS_MAKE_SOURCE_LOGGER(trace, trace);
	FTS_MAKE_SOURCE_LOGGER(debug, debug);
	FTS_MAKE_SOURCE_LOGGER(info, info);
	FTS_MAKE_SOURCE_LOGGER(warn, warn);
	FTS_MAKE_SOURCE_LOGGER(error, err);
	FTS_MAKE_SOURCE_LOGGER(critical, critical);

	[[nodiscard]] inline std::optional<std::filesystem::path> log_directory()
	{
		wchar_t* buffer = nullptr;
		const auto result = REX::W32::SHGetKnownFolderPath(REX::W32::FOLDERID_Documents, 0, nullptr, &buffer);
		std::unique_ptr<wchar_t[], decltype(&REX::W32::CoTaskMemFree)> owner(buffer, REX::W32::CoTaskMemFree);
		if (result != 0 || !owner) {
			return std::nullopt;
		}
		return std::filesystem::path(owner.get()) / "My Games/Fallout4/F4SE";
	}
}

#undef FTS_MAKE_SOURCE_LOGGER
