#pragma once

#include <algorithm>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace FTS::Foundation
{
	struct FormIdentity
	{
		std::uint32_t localFormID{ 0 };
		std::string modFileName;

		[[nodiscard]] static constexpr char FoldAscii(char c) noexcept
		{
			return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
		}

		[[nodiscard]] static std::string NormalizePluginName(std::string_view name)
		{
			std::string out(name);
			for (auto& c : out) {
				c = FoldAscii(c);
			}
			return out;
		}

		[[nodiscard]] std::string Key() const
		{
			return std::format("{:08X}:{}", localFormID & 0x00FFFFFFu, NormalizePluginName(modFileName));
		}

		[[nodiscard]] bool Valid() const noexcept
		{
			return localFormID != 0 &&
			       localFormID <= 0x00FFFFFFu &&
			       !modFileName.empty() &&
			       modFileName.find_first_of("/\\:|<>\"?*\r\n") == std::string::npos;
		}

		[[nodiscard]] bool operator==(const FormIdentity& other) const noexcept
		{
			return (localFormID & 0x00FFFFFFu) == (other.localFormID & 0x00FFFFFFu) &&
			       modFileName.size() == other.modFileName.size() &&
			       std::equal(modFileName.begin(), modFileName.end(), other.modFileName.begin(),
			           [](char a, char b) { return FoldAscii(a) == FoldAscii(b); });
		}
	};

	[[nodiscard]] inline std::string AttachmentKey(std::span<const FormIdentity> mods)
	{
		std::vector<std::string> keys;
		keys.reserve(mods.size());
		for (const auto& mod : mods) {
			if (mod.Valid()) {
				keys.push_back(mod.Key());
			}
		}
		std::sort(keys.begin(), keys.end());
		keys.erase(std::unique(keys.begin(), keys.end()), keys.end());

		std::string joined;
		for (const auto& key : keys) {
			joined += key;
			joined.push_back('|');
		}
		return joined;
	}

	struct ScopeMatch
	{
		FormIdentity weapon{};
		std::vector<FormIdentity> requiredMods;

		[[nodiscard]] bool Empty() const noexcept
		{
			return weapon.localFormID == 0 && weapon.modFileName.empty() && requiredMods.empty();
		}

		[[nodiscard]] bool Valid() const noexcept
		{
			if (Empty()) {
				return true;
			}
			return weapon.Valid() &&
			       std::all_of(requiredMods.begin(), requiredMods.end(), [](const FormIdentity& m) { return m.Valid(); });
		}

		[[nodiscard]] std::string Key() const
		{
			return Empty() ? std::string{} : "|weapon=" + weapon.Key() + "|mods=" + AttachmentKey(requiredMods);
		}

		[[nodiscard]] std::size_t Specificity() const
		{
			if (Empty()) {
				return 0;
			}
			const auto key = AttachmentKey(requiredMods);
			// +1 for explicit weapon match, +1 per required secondary OMOD
			return 1u + static_cast<std::size_t>(std::count(key.begin(), key.end(), '|'));
		}

		[[nodiscard]] bool Matches(const FormIdentity& equippedWeapon, std::span<const FormIdentity> equippedMods) const
		{
			if (Empty()) {
				return true;
			}
			if (!Valid() || !(weapon == equippedWeapon)) {
				return false;
			}
			return std::all_of(requiredMods.begin(), requiredMods.end(), [&](const FormIdentity& req) {
				return std::find(equippedMods.begin(), equippedMods.end(), req) != equippedMods.end();
			});
		}
	};

	struct ScopeRule
	{
		FormIdentity target{}; // Primary sight OMOD or base WEAP
		ScopeMatch match{};    // Optional weapon + attachment refinement
	};

	struct ScopeMatchResult
	{
		static constexpr std::size_t kNone = static_cast<std::size_t>(-1);
		std::size_t index{ kNone };
		bool ambiguous{ false };
	};

	// Order-independent highest-specificity selector:
	// OMOD target beats bare base-weapon target at equal match specificity so attaching a scope OMOD overrides iron-sight weapon configs.
	[[nodiscard]] inline ScopeMatchResult SelectBestScopeRule(
		std::span<const ScopeRule> rules,
		const FormIdentity& equippedWeapon,
		std::span<const FormIdentity> equippedMods)
	{
		ScopeMatchResult best{};
		std::size_t bestScore = 0;

		for (std::size_t i = 0; i < rules.size(); ++i) {
			const auto& rule = rules[i];
			if (!rule.target.Valid()) {
				continue;
			}

			const bool isAttachmentTarget =
				std::find(equippedMods.begin(), equippedMods.end(), rule.target) != equippedMods.end();
			const bool isWeaponTarget = (rule.target == equippedWeapon);
			if (!isAttachmentTarget && !isWeaponTarget) {
				continue;
			}
			if (!rule.match.Matches(equippedWeapon, equippedMods)) {
				continue;
			}

			// Attachment OMOD targets get weight*2 + 1; bare WEAP targets get weight*2
			const std::size_t score = rule.match.Specificity() * 2u + (isAttachmentTarget ? 2u : 1u);
			if (best.index == ScopeMatchResult::kNone || score > bestScore) {
				best = { i, false };
				bestScore = score;
			} else if (score == bestScore) {
				best.ambiguous = true;
			}
		}
		return best;
	}

	[[nodiscard]] inline std::string MakeSafeConfigFilename(
		const FormIdentity& target,
		const ScopeMatch& match,
		std::string_view label = {})
	{
		std::string stem;
		if (!label.empty()) {
			for (char c : label) {
				if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
					stem.push_back(c);
				} else if (c == ' ') {
					stem.push_back('_');
				}
			}
			if (!stem.empty()) {
				stem.push_back('_');
			}
		}

		std::string pluginStem = target.modFileName;
		if (const auto dot = pluginStem.find_last_of('.'); dot != std::string::npos) {
			pluginStem.erase(dot);
		}
		for (auto& c : pluginStem) {
			if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
				continue;
			}
			c = '_';
		}

		stem += std::format("{}_{:08X}", pluginStem, target.localFormID & 0x00FFFFFFu);

		{
			std::uint64_t hash = 14695981039346656037ULL;
			for (const unsigned char c : target.Key() + match.Key()) {
				hash ^= c;
				hash *= 1099511628211ULL;
			}
			stem += std::format("__v{:016X}", hash);
		}
		stem += ".json";
		return stem;
	}
}
