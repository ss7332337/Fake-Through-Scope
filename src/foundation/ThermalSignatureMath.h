#pragma once

#include "foundation/StringUtils.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <unordered_map>

namespace FTS::Foundation::Thermal
{
	// 8-bit private D24S8 / D32S8X24 stencil thermal encoding (0.255).
	// Owned exclusively by FTS's private thermal actor depth-stencil target.
	inline constexpr std::uint8_t kStencilSky = 0;
	inline constexpr std::uint8_t kStencilStaticCold = 1;
	inline constexpr std::uint8_t kStencilColdCorpse = 2;
	inline constexpr std::uint8_t kStencilFoliageOrWater = 3;
	inline constexpr std::uint8_t kStencilActorWeaponMin = 4;
	inline constexpr std::uint8_t kStencilActorWeaponMax = 15;
	inline constexpr std::uint8_t kStencilHotEmitter = 24;
	// Internal CPU lookup sentinel when a shared static VB/IB belongs to actors with conflicting thermal states.
	// Never written to the GPU stencil target.
	inline constexpr std::uint8_t kStencilAmbiguousShared = 25;

	inline constexpr std::uint8_t kStencilMechanicalMin = 32;
	inline constexpr std::uint8_t kStencilMechanicalMax = 95;

	inline constexpr std::uint8_t kStencilBiologicalMin = 128;
	inline constexpr std::uint8_t kStencilBiologicalMax = 255;

	// 2-bit engine-primary anatomical/equipment tier packed into the low 2 bits of biological stencils [128.255].
	// The upper 5 bits ((st - 128) >> 2) encode 31 continuous metabolic / post-mortem Newton cooling levels.
	enum class BioPartTier : std::uint8_t
	{
		kOutfitAuto = 0,     // Skinned inner clothing / underarmor / combined outfit (~84% warmth)
		kBareSkin = 1,       // Authoritative bare skin / FaceGen BSDynamicTriShape head (skin warmth)
		kEyeCore = 2,        // Authoritative eye / vascular tear-film hotspot (106% warmth)
		kHairOrHeadgear = 3, // Authoritative outer armor plates, helmet/gasmask, Pip-Boy, hair/beard (~60% warmth)
	};

	// Maximum normalized biological heat represented at stencil 255 (e.g. Glowing Ones = 1.25).
	inline constexpr float kMaxBiologicalHeat = 1.25f;

	enum class SignatureKind : std::uint8_t
	{
		kAmbientCold = 0,
		kMechanical = 1,
		kBiological = 2,
	};

	struct SignatureProfile
	{
		SignatureKind kind{ SignatureKind::kBiological };
		float baseHeat{ 1.0f };
	};

	using FTS::Foundation::ContainsIgnoreCase;

	[[nodiscard]] constexpr SignatureProfile ClassifyRaceEditorId(
		std::string_view raceEditorId,
		bool inPowerArmor = false,
		bool mechanicalKeyword = false) noexcept
	{
		if (inPowerArmor || ContainsIgnoreCase(raceEditorId, "PowerArmor")) {
			return { SignatureKind::kMechanical, 0.68f };
		}
		if (mechanicalKeyword ||
			ContainsIgnoreCase(raceEditorId, "Robot") ||
			ContainsIgnoreCase(raceEditorId, "Turret") ||
			ContainsIgnoreCase(raceEditorId, "Assaultron") ||
			ContainsIgnoreCase(raceEditorId, "Protectron") ||
			ContainsIgnoreCase(raceEditorId, "Handy") ||
			ContainsIgnoreCase(raceEditorId, "Gutsy") ||
			ContainsIgnoreCase(raceEditorId, "SentryBot") ||
			ContainsIgnoreCase(raceEditorId, "Eyebot") ||
			ContainsIgnoreCase(raceEditorId, "SynthGen1") ||
			ContainsIgnoreCase(raceEditorId, "SynthGen2") ||
			ContainsIgnoreCase(raceEditorId, "Vertibird") ||
			ContainsIgnoreCase(raceEditorId, "LibertyPrime")) {
			return { SignatureKind::kMechanical, 0.45f };
		}
		if (ContainsIgnoreCase(raceEditorId, "Glowing")) {
			return { SignatureKind::kBiological, 1.25f };
		}
		if (ContainsIgnoreCase(raceEditorId, "Mirelurk") ||
			ContainsIgnoreCase(raceEditorId, "RadScorpion") ||
			ContainsIgnoreCase(raceEditorId, "Bloodbug") ||
			ContainsIgnoreCase(raceEditorId, "Bloatfly") ||
			ContainsIgnoreCase(raceEditorId, "Stingwing") ||
			ContainsIgnoreCase(raceEditorId, "RadRoach")) {
			return { SignatureKind::kBiological, 0.64f };
		}
		return { SignatureKind::kBiological, 1.0f };
	}

	// Newton's Law of Cooling: exponential post-mortem decay toward ambient cold (0.0).
	[[nodiscard]] inline float ComputePostMortemHeat(
		float initialHeat,
		float elapsedSeconds,
		float coolingTauSeconds) noexcept
	{
		if (!(initialHeat > 0.0f) || !std::isfinite(initialHeat)) {
			return 0.0f;
		}
		if (!(elapsedSeconds > 0.0f) || !std::isfinite(elapsedSeconds)) {
			return initialHeat;
		}
		const float tau = std::max(coolingTauSeconds, 1.0f);
		const float decayed = initialHeat * std::exp(-elapsedSeconds / tau);
		return (decayed >= 0.015f) ? decayed : 0.0f;
	}

	[[nodiscard]] inline std::uint8_t EncodeMechanicalStencil(float heat) noexcept
	{
		if (!(heat > 0.015f) || !std::isfinite(heat)) {
			return kStencilColdCorpse;
		}
		const float t = std::clamp(heat, 0.0f, 1.0f);
		const int span = static_cast<int>(kStencilMechanicalMax - kStencilMechanicalMin);
		return static_cast<std::uint8_t>(kStencilMechanicalMin + static_cast<int>(std::lround(t * static_cast<float>(span))));
	}

	// Encodes held firearm barrel / suppressor heat across stencil slots [4.15] (4 = cold carry steel, 15 = glowing hot barrel).
	[[nodiscard]] inline std::uint8_t EncodeWeaponStencil(float weaponHeat) noexcept
	{
		if (!(weaponHeat > 0.02f) || !std::isfinite(weaponHeat)) {
			return kStencilActorWeaponMin;
		}
		const float t = std::clamp(weaponHeat, 0.0f, 1.0f);
		const int span = static_cast<int>(kStencilActorWeaponMax - kStencilActorWeaponMin);
		return static_cast<std::uint8_t>(
			kStencilActorWeaponMin + std::clamp(static_cast<int>(std::lround(t * static_cast<float>(span))), 0, span));
	}

	[[nodiscard]] inline std::uint8_t EncodeBiologicalStencil(
		float heat,
		BioPartTier tier = BioPartTier::kOutfitAuto) noexcept
	{
		if (!(heat > 0.015f) || !std::isfinite(heat)) {
			return kStencilColdCorpse;
		}
		const float t = std::clamp(heat / kMaxBiologicalHeat, 0.0f, 1.0f);
		const int slot = std::clamp(static_cast<int>(std::lround(t * 31.0f)), 1, 31);
		return static_cast<std::uint8_t>(
			kStencilBiologicalMin + ((slot << 2) | (static_cast<int>(tier) & 3)));
	}

	[[nodiscard]] constexpr std::uint8_t ApplyBiologicalPartTier(
		std::uint8_t actorStencil,
		BioPartTier tier) noexcept
	{
		if (actorStencil < kStencilBiologicalMin) {
			return actorStencil;
		}
		return static_cast<std::uint8_t>((actorStencil & ~3u) | (static_cast<std::uint8_t>(tier) & 3u));
	}

	[[nodiscard]] inline std::uint8_t EncodeSignatureStencil(SignatureProfile profile, float effectiveHeat) noexcept
	{
		switch (profile.kind) {
		case SignatureKind::kMechanical:
			return EncodeMechanicalStencil(effectiveHeat);
		case SignatureKind::kBiological:
			return EncodeBiologicalStencil(effectiveHeat);
		default:
			return kStencilStaticCold;
		}
	}

	[[nodiscard]] inline bool ConflictingSharedStencils(std::uint8_t a, std::uint8_t b) noexcept
	{
		if (a == b) {
			return false;
		}
		if (a == kStencilAmbiguousShared || b == kStencilAmbiguousShared) {
			return true;
		}
		const auto band = [](std::uint8_t s) noexcept -> int {
			if (s >= kStencilBiologicalMin) return 3;
			if (s >= kStencilMechanicalMin && s <= kStencilMechanicalMax) return 2;
			if (s >= kStencilActorWeaponMin && s <= kStencilActorWeaponMax) return 1;
			return 0; // cold corpse / static
		};
		const int ba = band(a);
		const int bb = band(b);
		if (ba != bb) {
			return true;
		}
		if (ba == 1) {
			return std::abs(static_cast<int>(a) - static_cast<int>(b)) > 2;
		}
		if (ba == 3) {
			const int slotA = (static_cast<int>(a) - kStencilBiologicalMin) >> 2;
			const int slotB = (static_cast<int>(b) - kStencilBiologicalMin) >> 2;
			return std::abs(slotA - slotB) > 3;
		}
		return std::abs(static_cast<int>(a) - static_cast<int>(b)) > 8;
	}

	// Tracks observed living actors so freshly killed targets cool down smoothly
	// while pre-placed world corpses that were already dead remain at ambient cold.
	class ActorThermalLedger
	{
	public:
		struct Record
		{
			SignatureProfile profile{};
			double deathTimestampSeconds{ -1.0 };
			double lastSeenSeconds{ 0.0 };
			double lastWeaponSeconds{ -1.0 };
			float weaponHeat{ 0.0f };
			bool observedAlive{ false };
			bool wasFiring{ false };
		};

		void Clear() noexcept
		{
			m_records.clear();
		}

		[[nodiscard]] std::uint8_t Evaluate(
			std::uint32_t formId,
			SignatureProfile profile,
			bool isDead,
			double nowSeconds,
			float coolingTauSeconds)
		{
			if (formId == 0) {
				return kStencilStaticCold;
			}
			auto [it, inserted] = m_records.try_emplace(formId);
			auto& rec = it->second;
			rec.profile = profile;
			rec.lastSeenSeconds = nowSeconds;

			if (!isDead) {
				rec.observedAlive = true;
				rec.deathTimestampSeconds = -1.0;
				return EncodeSignatureStencil(profile, profile.baseHeat);
			}

			if (!rec.observedAlive) {
				return kStencilColdCorpse;
			}

			if (rec.deathTimestampSeconds < 0.0 || nowSeconds < rec.deathTimestampSeconds) {
				rec.deathTimestampSeconds = nowSeconds;
			}
			const float elapsed = static_cast<float>(nowSeconds - rec.deathTimestampSeconds);
			const float remaining = ComputePostMortemHeat(profile.baseHeat, elapsed, coolingTauSeconds);
			return EncodeSignatureStencil(profile, remaining);
		}

		// Accumulates firearm barrel heat on active discharge and applies Newton cooling between bursts.
		[[nodiscard]] std::uint8_t EvaluateWeapon(
			std::uint32_t formId,
			bool isFiring,
			double nowSeconds,
			float barrelCoolingTauSeconds = 32.0f)
		{
			if (formId == 0) {
				return kStencilActorWeaponMin;
			}
			auto [it, inserted] = m_records.try_emplace(formId);
			auto& rec = it->second;
			if (rec.lastWeaponSeconds >= 0.0 && nowSeconds >= rec.lastWeaponSeconds) {
				const float dt = static_cast<float>(nowSeconds - rec.lastWeaponSeconds);
				if (dt > 0.0f) {
					rec.weaponHeat = ComputePostMortemHeat(rec.weaponHeat, dt, std::max(barrelCoolingTauSeconds, 4.0f));
				}
				if (isFiring) {
					const float shotGain = rec.wasFiring ? std::min(dt * 0.65f, 0.22f) : 0.18f;
					rec.weaponHeat = std::clamp(rec.weaponHeat + shotGain, 0.0f, 1.0f);
				}
			} else if (isFiring) {
				rec.weaponHeat = std::clamp(rec.weaponHeat + 0.18f, 0.0f, 1.0f);
			}
			rec.lastWeaponSeconds = nowSeconds;
			rec.wasFiring = isFiring;
			return EncodeWeaponStencil(rec.weaponHeat);
		}

		void PruneStale(double nowSeconds, double maxUnseenSeconds = 300.0)
		{
			std::erase_if(m_records, [&](const auto& kv) {
				return (nowSeconds - kv.second.lastSeenSeconds) > maxUnseenSeconds;
			});
		}

		[[nodiscard]] std::size_t Size() const noexcept { return m_records.size(); }

	private:
		std::unordered_map<std::uint32_t, Record> m_records;
	};
}
