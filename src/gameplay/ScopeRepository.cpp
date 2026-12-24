#include "gameplay/ScopeRepository.h"
#include "foundation/ScopeConfigJson.h"

#include <algorithm>
#include <mutex>
#include <Windows.h>
#include <fstream>
#include <sstream>

namespace FTS::Gameplay
{
	namespace
	{
		std::string Utf8(const std::filesystem::path& path)
		{
			const auto bytes = path.generic_u8string();
			return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
		}

		std::filesystem::path Native(const std::string& path)
		{
			return std::u8string(path.begin(), path.end());
		}

		std::optional<std::string> ReadFileToString(const std::filesystem::path& path)
		{
			std::error_code ec;
			if (!std::filesystem::exists(path, ec) || !std::filesystem::is_regular_file(path, ec)) {
				return std::nullopt;
			}
			std::ifstream in(path, std::ios::binary);
			if (!in) {
				return std::nullopt;
			}
			std::ostringstream ss;
			ss << in.rdbuf();
			return ss.str();
		}
	}

	ScopeRepository& ScopeRepository::Get() noexcept
	{
		static ScopeRepository instance;
		return instance;
	}

	bool ScopeRepository::WriteFileAtomic(const std::filesystem::path& path, std::string_view content, bool replace)
	{
		std::error_code ec;
		if (path.has_parent_path()) {
			std::filesystem::create_directories(path.parent_path(), ec);
		}

		auto tmpPath = path;
		tmpPath += std::format(".{}.tmp", GetCurrentProcessId());
		{
			std::ofstream out(tmpPath, std::ios::binary | std::ios::noreplace);
			if (!out) {
				logger::error("Failed to open temp file for atomic write: {}", Utf8(tmpPath));
				return false;
			}
			out.write(content.data(), static_cast<std::streamsize>(content.size()));
			out.close();
			if (!out.good()) {
				std::filesystem::remove(tmpPath, ec);
				logger::error("Failed writing temp config file: {}", Utf8(tmpPath));
				return false;
			}
		}

		if (!MoveFileExW(tmpPath.c_str(), path.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0)) {
			const auto err = GetLastError();
			std::filesystem::remove(tmpPath, ec);
			logger::error("Cannot publish config {} (Win32 {})", Utf8(path), err);
			return false;
		}
		return true;
	}


	void ScopeRepository::LoadAll()
	{
		std::unique_lock lock(m_mutex);

		// 1. Global FTSConfig.json
		const std::filesystem::path globalPath{ kGlobalConfigPath };
		if (auto text = ReadFileToString(globalPath)) {
			Foundation::GlobalConfig parsed{};
			const auto res = Foundation::ParseGlobalConfigJson(*text, parsed);
			if (res.ok) {
				m_globalConfig = std::move(parsed);
			} else {
				logger::warn("FTSConfig.json parse warning ({}), keeping safe defaults", res.error);
			}
		} else {
			// Auto-create clean default FTSConfig.json on first run
			WriteFileAtomic(globalPath, Foundation::SerializeGlobalConfigJson(m_globalConfig));
		}
		SyncGlobalAtomicsLocked();

		// 2. Scope configs under Data/F4SE/Plugins/FTS/*.json (excluding Languages/ subdirectory)
		m_configsByKey.clear();
		auto loadDirectory = [&](const std::filesystem::path& dirPath, bool overlay) {
			std::error_code ec;
			if (std::filesystem::exists(dirPath, ec)) {
				for (auto it = std::filesystem::recursive_directory_iterator(dirPath, ec);
					it != std::filesystem::recursive_directory_iterator();
					it.increment(ec)) {
					if (ec || !it->is_regular_file(ec)) {
						continue;
					}
					const auto& filePath = it->path();
					const auto pathStr = Utf8(filePath);
					if (pathStr.find("__folder_managed_by_vortex") != std::string::npos ||
						pathStr.find("/Languages/") != std::string::npos) {
						continue;
					}
					auto ext = Utf8(filePath.extension());
					for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					if (ext != ".json") {
						continue;
					}

					auto text = ReadFileToString(filePath);
					if (!text) {
						continue;
					}

					auto cfg = std::make_shared<Foundation::ScopeConfig>();
					const auto res = Foundation::ParseScopeConfigJson(*text, *cfg);
					if (!res.ok) {
						logger::warn("Skipping malformed scope config '{}': {}", pathStr, res.error);
						continue;
					}
					cfg->sourceFilePath = Utf8(filePath);
					if (cfg->displayName.empty()) {
						cfg->displayName = Utf8(filePath.stem());
					}
					const auto key = cfg->ConfigKey();
					if (const auto old = m_configsByKey.find(key); old != m_configsByKey.end() && !overlay) {
						logger::warn("Duplicate key {} in {} and {}. Using first path in lexical order.", key, old->second->sourceFilePath, pathStr);
						if (old->second->sourceFilePath <= pathStr) continue;
					}
					m_configsByKey[key] = std::move(cfg);
				}
			} else {
				std::filesystem::create_directories(dirPath, ec);
			}
		};
		loadDirectory(kScopeConfigsDir, false);

		RebuildIndicesLocked();
		logger::info("ScopeRepository loaded {} scope configs ({} ESP-free v2, {} legacy v1 keywords)",
			m_configsByKey.size(), m_espFreeConfigs.size(), m_legacyByKeyword.size());
	}

	void ScopeRepository::RebuildIndicesLocked()
	{
		m_espFreeRules.clear();
		m_espFreeConfigs.clear();
		m_legacyByKeyword.clear();

		// Deterministic sort by key so rule order never depends on filesystem traversal order
		std::vector<std::shared_ptr<Foundation::ScopeConfig>> sorted;
		sorted.reserve(m_configsByKey.size());
		for (const auto& [_, cfg] : m_configsByKey) {
			sorted.push_back(cfg);
		}
		std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
			return a->ConfigKey() < b->ConfigKey();
		});

		for (const auto& cfg : sorted) {
			if (cfg->IsModernEspFree()) {
				m_espFreeRules.push_back({ cfg->targetForm, cfg->match });
				m_espFreeConfigs.push_back(cfg);
			}
			if (cfg->IsLegacyKeywordPatch()) {
				m_legacyByKeyword[cfg->legacyKeywordEditorID].push_back(cfg);
			}
		}
		for (auto& [_, candidates] : m_legacyByKeyword) {
			std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
				return a->stanceRules.additionalWeaponKeywords.size() > b->stanceRules.additionalWeaponKeywords.size();
			});
		}
	}

	bool ScopeRepository::SaveGlobalConfig(const Foundation::GlobalConfig& config)
	try {
		std::unique_lock lock(m_mutex);
		if (!WriteFileAtomic(kGlobalConfigPath, Foundation::SerializeGlobalConfigJson(config))) return false;
		m_globalConfig = config;
		SyncGlobalAtomicsLocked();
		return true;
	} catch (const std::exception& e) {
		logger::error("Global config save failed: {}", e.what());
		return false;
	}

	bool ScopeRepository::SaveScopeConfig(Foundation::ScopeConfig& config)
	try {
		if ((!config.IsModernEspFree() && !config.IsLegacyKeywordPatch()) || !config.match.Valid()) return false;
		std::unique_lock lock(m_mutex);
		const bool editing = !config.sourceFilePath.empty();
		const auto key = config.ConfigKey();
		auto original = m_configsByKey.end();
		if (editing) {
			original = std::find_if(m_configsByKey.begin(), m_configsByKey.end(), [&](const auto& entry) {
				return entry.second->sourceFilePath == config.sourceFilePath;
			});
			if (original == m_configsByKey.end()) return false;
		}
		std::filesystem::path dir{ kScopeConfigsDir };
		const auto path = editing ? Native(config.sourceFilePath) :
			dir / Foundation::MakeSafeConfigFilename(config.targetForm, config.match, config.displayName);
		if (auto conflict = m_configsByKey.find(key); conflict != m_configsByKey.end() && conflict != original) {
			{
				logger::warn("Duplicate scope key {} already saved in {}", key, conflict->second->sourceFilePath);
				return false;
			}
		}
		auto stored = std::make_shared<Foundation::ScopeConfig>(config);
		stored->sourceFilePath = Utf8(path);
		if (!WriteFileAtomic(path, Foundation::SerializeScopeConfigJson(config), editing)) return false;
		config.sourceFilePath = stored->sourceFilePath;
		if (editing) m_configsByKey.erase(original);
		m_configsByKey[key] = std::move(stored);
		RebuildIndicesLocked();
		logger::info("Saved scope config '{}' -> {}", key, config.sourceFilePath);
		return true;
	} catch (const std::exception& e) {
		logger::error("Scope save failed: {}", e.what());
		return false;
	}

	bool ScopeRepository::DeleteScopeConfig(const std::string& configKey)
	{
		std::unique_lock lock(m_mutex);
		const auto it = m_configsByKey.find(configKey);
		if (it == m_configsByKey.end()) return false;
		const auto path = Native(it->second->sourceFilePath);
		std::error_code ec;
		if (!std::filesystem::is_regular_file(path, ec) || !std::filesystem::remove(path, ec)) {
			logger::warn("Cannot delete {} ({})", it->second->sourceFilePath, ec.message());
			return false;
		}
		m_configsByKey.erase(it);
		RebuildIndicesLocked();
		return true;
	}

	bool ScopeRepository::ReloadSingleConfig(const std::string& configKey)
	{
		std::unique_lock lock(m_mutex);
		const auto it = m_configsByKey.find(configKey);
		if (it == m_configsByKey.end()) return false;
		const auto filePath = Native(it->second->sourceFilePath);
		auto text = ReadFileToString(filePath);
		if (!text) {
			return false;
		}

		auto reloaded = std::make_shared<Foundation::ScopeConfig>();
		if (!Foundation::ParseScopeConfigJson(*text, *reloaded).ok) {
			return false;
		}
		reloaded->sourceFilePath = Utf8(filePath);
		if (reloaded->displayName.empty()) {
			reloaded->displayName = Utf8(filePath.stem());
		}

		if (reloaded->ConfigKey() != configKey && m_configsByKey.contains(reloaded->ConfigKey())) return false;
		m_configsByKey.erase(configKey);
		m_configsByKey[reloaded->ConfigKey()] = std::move(reloaded);
		RebuildIndicesLocked();
		return true;
	}

	Foundation::GlobalConfig ScopeRepository::GetGlobalConfig() const
	{
		std::shared_lock lock(m_mutex);
		return m_globalConfig;
	}

	void ScopeRepository::SyncGlobalAtomicsLocked() noexcept
	{
		m_enableRenderBeforeUI.store(m_globalConfig.enableRenderBeforeUI, std::memory_order_relaxed);
		m_guiKey.store(m_globalConfig.guiKey, std::memory_order_relaxed);
		m_nvKey.store(m_globalConfig.nvKey, std::memory_order_relaxed);
		m_comboNvKey.store(m_globalConfig.comboNVKey, std::memory_order_relaxed);
		m_thermalPaletteKey.store(m_globalConfig.thermalPaletteKey, std::memory_order_relaxed);
		m_comboThermalPaletteKey.store(m_globalConfig.comboThermalPaletteKey, std::memory_order_relaxed);
		m_globalConfigGen.fetch_add(1, std::memory_order_release);
	}

	void ScopeRepository::UpdateGlobalConfig(const Foundation::GlobalConfig& cfg)
	{
		std::unique_lock lock(m_mutex);
		m_globalConfig = cfg;
		SyncGlobalAtomicsLocked();
	}

	std::shared_ptr<const Foundation::ScopeConfig> ScopeRepository::MatchEspFreeConfig(
		const Foundation::FormIdentity& weapon,
		std::span<const Foundation::FormIdentity> attachedMods) const
	{
		std::shared_lock lock(m_mutex);
		const auto res = Foundation::SelectBestScopeRule(m_espFreeRules, weapon, attachedMods);
		if (res.index == Foundation::ScopeMatchResult::kNone || res.index >= m_espFreeConfigs.size()) {
			return nullptr;
		}
		return m_espFreeConfigs[res.index];
	}

	bool ScopeRepository::ShouldOverrideTtsForWeapon(
		const Foundation::FormIdentity& weapon,
		std::span<const Foundation::FormIdentity> attachedMods) const noexcept
	{
		try {
			const auto matched = MatchEspFreeConfig(weapon, attachedMods);
			return matched && matched->overrideTts;
		} catch (...) {
			return false;
		}
	}

	std::vector<std::shared_ptr<const Foundation::ScopeConfig>> ScopeRepository::FindLegacyKeywordCandidates(
		std::string_view keywordEditorID) const
	{
		std::shared_lock lock(m_mutex);
		const auto it = m_legacyByKeyword.find(std::string(keywordEditorID));
		if (it == m_legacyByKeyword.end()) {
			return {};
		}
		return it->second;
	}

	std::shared_ptr<const Foundation::ScopeConfig> ScopeRepository::GetConfigByKey(const std::string& key) const
	{
		std::shared_lock lock(m_mutex);
		const auto it = m_configsByKey.find(key);
		return it != m_configsByKey.end() ? it->second : nullptr;
	}

	std::vector<std::shared_ptr<const Foundation::ScopeConfig>> ScopeRepository::ListAllConfigs() const
	{
		std::shared_lock lock(m_mutex);
		std::vector<std::shared_ptr<const Foundation::ScopeConfig>> out;
		out.reserve(m_configsByKey.size());
		for (const auto& [_, cfg] : m_configsByKey) {
			out.push_back(cfg);
		}
		std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
			return a->displayName < b->displayName;
		});
		return out;
	}

	std::vector<std::string> ScopeRepository::ScanAvailableReticleTextures() const
	{
		std::vector<std::string> result;
		std::error_code ec;
		const std::filesystem::path dir{ kReticlesDir };
		if (!std::filesystem::exists(dir, ec)) {
			return result;
		}
		for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
			it != std::filesystem::recursive_directory_iterator();
			it.increment(ec)) {
			if (ec || !it->is_regular_file(ec)) {
				continue;
			}
			auto ext = Utf8(it->path().extension());
			for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (ext == ".dds" || ext == ".png") {
				result.push_back(Utf8(it->path()));
			}
		}
		std::sort(result.begin(), result.end());
		return result;
	}
}
