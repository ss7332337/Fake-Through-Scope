#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>

namespace FTS::Foundation
{
	enum class ScriptGroup
	{
		kLatin,
		kCyrillic,
		kSimplifiedChinese,
		kTraditionalChinese,
		kJapanese,
		kKorean
	};

	struct LanguageDescriptor
	{
		std::string_view code;
		std::string_view nativeName;
		std::string_view englishName;
		ScriptGroup script;
		std::string_view sampleText;
	};

	inline constexpr std::string_view kAutoLanguageCode = "auto";
	inline constexpr std::string_view kDefaultFallbackLanguageCode = "en";

	inline constexpr std::array<LanguageDescriptor, 17> kSupportedLanguages{ {
		{ "en",    "English",            "English",                ScriptGroup::kLatin,              "Scope" },
		{ "zh_CN", "简体中文",           "Simplified Chinese",     ScriptGroup::kSimplifiedChinese,  "瞄准镜配置" },
		{ "zh_TW", "繁體中文",           "Traditional Chinese",    ScriptGroup::kTraditionalChinese, "瞄準鏡設定" },
		{ "ja",    "日本語",             "Japanese",               ScriptGroup::kJapanese,           "スコープ照準" },
		{ "ko",    "한국어",             "Korean",                 ScriptGroup::kKorean,             "조준경설정" },
		{ "ru",    "Русский",            "Russian",                ScriptGroup::kCyrillic,           "Прицел" },
		{ "uk",    "Українська",         "Ukrainian",              ScriptGroup::kCyrillic,           "Прицілґєї" },
		{ "de",    "Deutsch",            "German",                 ScriptGroup::kLatin,              "ZielfernrohrÄÖÜß" },
		{ "fr",    "Français",           "French",                 ScriptGroup::kLatin,              "LunetteÉÈÊÇ" },
		{ "es",    "Español",            "Spanish",                ScriptGroup::kLatin,              "MiraÓpticaÑ" },
		{ "pt_BR", "Português (Brasil)", "Portuguese (Brazil)",    ScriptGroup::kLatin,              "LunetaÃÕÇ" },
		{ "it",    "Italiano",           "Italian",                ScriptGroup::kLatin,              "MirinoÀÈÌÒÙ" },
		{ "pl",    "Polski",             "Polish",                 ScriptGroup::kLatin,              "CelownikĄĆĘŁŃŚŹŻ" },
		{ "tr",    "Türkçe",             "Turkish",                ScriptGroup::kLatin,              "DürbünĞıİşÖÜ" },
		{ "cs",    "Čeština",            "Czech",                  ScriptGroup::kLatin,              "PuškohledČĎĚŇŘŠŤŮŽ" },
		{ "nl",    "Nederlands",         "Dutch",                  ScriptGroup::kLatin,              "Richtkijker" },
		{ "vi",    "Tiếng Việt",         "Vietnamese",             ScriptGroup::kLatin,              "Ống ngắm Đệ" }
	} };

	namespace detail
	{
		[[nodiscard]] inline std::string ToLowerNormalizedLocale(std::string_view raw)
		{
			std::string out;
			out.reserve(raw.size());
			for (char ch : raw) {
				if (ch == '_') {
					out.push_back('-');
				} else if (!std::isspace(static_cast<unsigned char>(ch))) {
					out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
				}
			}
			return out;
		}
	}

	[[nodiscard]] inline bool IsAutoLanguageSetting(std::string_view setting) noexcept
	{
		if (setting.empty()) {
			return true;
		}
		const std::string lower = detail::ToLowerNormalizedLocale(setting);
		return lower == "auto" || lower == "system";
	}

	[[nodiscard]] inline const LanguageDescriptor* FindLanguageDescriptor(std::string_view code) noexcept
	{
		if (code.empty()) {
			return nullptr;
		}
		const std::string norm = detail::ToLowerNormalizedLocale(code);
		for (const auto& desc : kSupportedLanguages) {
			if (detail::ToLowerNormalizedLocale(desc.code) == norm) {
				return &desc;
			}
		}
		return nullptr;
	}

	// Maps a BCP-47 locale tag (e.g. "zh-Hans-CN", "zh-HK", "pt-BR", "uk-UA", "en-GB")
	// to one of the 17 supported language codes. Falls back to "en" if unsupported.
	[[nodiscard]] inline std::string_view ResolveLocaleToLanguageCode(std::string_view localeName) noexcept
	{
		const std::string loc = detail::ToLowerNormalizedLocale(localeName);
		if (loc.empty()) {
			return kDefaultFallbackLanguageCode;
		}

		// Extract primary language subtag (before first '-')
		const std::size_t dashPos = loc.find('-');
		const std::string_view primary = (dashPos == std::string::npos)
			? std::string_view(loc)
			: std::string_view(loc).substr(0, dashPos);

		if (primary == "zh") {
			if (loc.find("hant") != std::string::npos ||
				loc.find("-tw") != std::string::npos ||
				loc.find("-hk") != std::string::npos ||
				loc.find("-mo") != std::string::npos) {
				return "zh_TW";
			}
			return "zh_CN";
		}
		if (primary == "en") return "en";
		if (primary == "ja") return "ja";
		if (primary == "ko") return "ko";
		if (primary == "ru") return "ru";
		if (primary == "uk") return "uk";
		if (primary == "de") return "de";
		if (primary == "fr") return "fr";
		if (primary == "es") return "es";
		if (primary == "pt") return "pt_BR";
		if (primary == "it") return "it";
		if (primary == "pl") return "pl";
		if (primary == "tr") return "tr";
		if (primary == "cs") return "cs";
		if (primary == "nl") return "nl";
		if (primary == "vi") return "vi";

		return kDefaultFallbackLanguageCode;
	}

	[[nodiscard]] inline std::string_view ResolveEffectiveLanguage(
		std::string_view configuredSetting,
		std::string_view detectedSystemLang) noexcept
	{
		if (IsAutoLanguageSetting(configuredSetting)) {
			if (const auto* sysDesc = FindLanguageDescriptor(detectedSystemLang)) {
				return sysDesc->code;
			}
			return ResolveLocaleToLanguageCode(detectedSystemLang);
		}
		if (const auto* direct = FindLanguageDescriptor(configuredSetting)) {
			return direct->code;
		}
		return ResolveLocaleToLanguageCode(configuredSetting);
	}
}
