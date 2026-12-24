#pragma once

#include "foundation/ScopeConfig.h"
#include "foundation/ScopeVariant.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace FTS::Gameplay
{
	class ScopeRepository
	{
	public:
		static ScopeRepository& Get() noexcept;

		void LoadAll();
		bool SaveGlobalConfig(const Foundation::GlobalConfig& config);
		bool SaveScopeConfig(Foundation::ScopeConfig& config);
		bool DeleteScopeConfig(const std::string& configKey);
		bool ReloadSingleConfig(const std::string& configKey);

		[[nodiscard]] Foundation::GlobalConfig GetGlobalConfig() const;
		void UpdateGlobalConfig(const Foundation::GlobalConfig& cfg);

		// Lock-free hot-path getters for render/input hooks (avoids locking & vector copies every frame).
		[[nodiscard]] bool GetEnableRenderBeforeUI() const noexcept { return m_enableRenderBeforeUI.load(std::memory_order_relaxed); }
		[[nodiscard]] int GetGuiKey() const noexcept { return m_guiKey.load(std::memory_order_relaxed); }
		[[nodiscard]] int GetNvKey() const noexcept { return m_nvKey.load(std::memory_order_relaxed); }
		[[nodiscard]] int GetComboNvKey() const noexcept { return m_comboNvKey.load(std::memory_order_relaxed); }
		[[nodiscard]] int GetThermalPaletteKey() const noexcept { return m_thermalPaletteKey.load(std::memory_order_relaxed); }
		[[nodiscard]] int GetComboThermalPaletteKey() const noexcept { return m_comboThermalPaletteKey.load(std::memory_order_relaxed); }
		[[nodiscard]] std::uint64_t GetGlobalConfigGeneration() const noexcept { return m_globalConfigGen.load(std::memory_order_acquire); }

		// Primary v2 ESP-free lookup (matches sight OMOD or WEAP + optional requiredMods by specificity).
		[[nodiscard]] std::shared_ptr<const Foundation::ScopeConfig> MatchEspFreeConfig(
			const Foundation::FormIdentity& weapon,
			std::span<const Foundation::FormIdentity> attachedMods) const;

		// Read-only coexistence query (acquires only repository shared_mutex, never game locks).
		[[nodiscard]] bool ShouldOverrideTtsForWeapon(
			const Foundation::FormIdentity& weapon,
			std::span<const Foundation::FormIdentity> attachedMods) const noexcept;

		// Optimized backward-compatibility lookup for v1 FTS_* keyword patches.
		[[nodiscard]] std::vector<std::shared_ptr<const Foundation::ScopeConfig>> FindLegacyKeywordCandidates(
			std::string_view keywordEditorID) const;

		[[nodiscard]] std::shared_ptr<const Foundation::ScopeConfig> GetConfigByKey(const std::string& key) const;
		[[nodiscard]] std::vector<std::shared_ptr<const Foundation::ScopeConfig>> ListAllConfigs() const;

		// Scan Data/Textures/FTS for available reticle textures (.dds / .png) for the in-game picker.
		[[nodiscard]] std::vector<std::string> ScanAvailableReticleTextures() const;

		static constexpr std::string_view kGlobalConfigPath = "Data/F4SE/Plugins/FTSConfig.json";
		static constexpr std::string_view kScopeConfigsDir = "Data/F4SE/Plugins/FTS";
		static constexpr std::string_view kReticlesDir = "Data/Textures/FTS";

	private:
		ScopeRepository() = default;

		void RebuildIndicesLocked();
		void SyncGlobalAtomicsLocked() noexcept;
		static bool WriteFileAtomic(const std::filesystem::path& path, std::string_view content, bool replace = true);

		mutable std::shared_mutex m_mutex;
		Foundation::GlobalConfig m_globalConfig{};
		std::atomic<bool> m_enableRenderBeforeUI{ true };
		std::atomic<int> m_guiKey{ 117 };
		std::atomic<int> m_nvKey{ 78 };
		std::atomic<int> m_comboNvKey{ -1 };
		std::atomic<int> m_thermalPaletteKey{ 66 };
		std::atomic<int> m_comboThermalPaletteKey{ -1 };
		std::atomic<std::uint64_t> m_globalConfigGen{ 1 };

		std::unordered_map<std::string, std::shared_ptr<Foundation::ScopeConfig>> m_configsByKey;

		// Compiled v2 ESP-free rule table
		std::vector<Foundation::ScopeRule> m_espFreeRules;
		std::vector<std::shared_ptr<const Foundation::ScopeConfig>> m_espFreeConfigs;

		// Legacy v1 FTS_* keyword multimap
		std::unordered_map<std::string, std::vector<std::shared_ptr<const Foundation::ScopeConfig>>> m_legacyByKeyword;
	};
}
