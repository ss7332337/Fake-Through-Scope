#pragma once

#include "foundation/LanguageCatalog.h"

#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace FTS::UI
{
	class LocalizationManager
	{
	public:
		static LocalizationManager& Get() noexcept;

		// Detects Windows UI/User locale and maps it to one of the 17 supported language codes.
		[[nodiscard]] static std::string DetectSystemLanguage();

		// Loads configured language ("auto" or explicit language code such as "zh_CN", "en", "ja", .).
		// Returns true if the effective language changed.
		bool LoadLanguage(std::string_view configuredSetting);

		[[nodiscard]] std::string GetConfiguredLanguage() const;
		[[nodiscard]] std::string GetEffectiveLanguage() const;
		[[nodiscard]] std::string GetDetectedSystemLanguage() const;
		[[nodiscard]] Foundation::ScriptGroup GetEffectiveScriptGroup() const;

		// Thread-safe lookup returning persistent C-string pointer suitable for ImGui labels.
		// Never returns empty string for non-empty keys (falls back to English, then key itself).
		[[nodiscard]] const char* Tr(std::string_view key) const;

		// Crash-safe positional placeholder formatting: replaces {0}, {1}, {2} in localized template.
		[[nodiscard]] std::string TrFormat(
			std::string_view key,
			std::string_view arg0 = {},
			std::string_view arg1 = {},
			std::string_view arg2 = {}) const;

		static constexpr std::string_view kLanguagesDir = "Data/F4SE/Plugins/FTS/Languages";

	private:
		using StringMap = std::unordered_map<std::string, std::string>;

		LocalizationManager();

		void PopulateBuiltinEn();
		static bool MergeLanguageFileInto(std::string_view langCode, StringMap& target);

		mutable std::shared_mutex m_mutex;
		std::string m_detectedSystemLang{ "en" };
		std::string m_configuredLang{ "auto" };
		std::string m_effectiveLang{ "en" };
		std::shared_ptr<const StringMap> m_activeStrings;
		std::vector<std::shared_ptr<const StringMap>> m_retiredTables;
		StringMap m_fallbackEn;
		mutable StringMap m_missingKeyCache;
	};

	[[nodiscard]] inline const char* LOC(std::string_view key)
	{
		return LocalizationManager::Get().Tr(key);
	}
}
