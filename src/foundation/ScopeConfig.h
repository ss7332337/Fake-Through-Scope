#pragma once

#include "foundation/ScopeVariant.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace FTS::Foundation
{
	struct MeshTransformOverride
	{
		std::string nodePath;
		std::array<float, 3> deltaTranslate{ 0.0f, 0.0f, 0.0f };
		std::array<float, 3> deltaRotateDeg{ 0.0f, 0.0f, 0.0f };
		float scaleMultiplier{ 1.0f };
	};

	struct BuiltinEyepieceSettings
	{
		bool enabled{ false };
		bool showHousingRing{ false }; // false = TTS-style pure procedural flat circular lens disc; true = also draw 3D black hollow eyepiece housing ring
		bool isRectangular{ false };   // false = circular disc & cylindrical ring; true = rectangular lens & hollow rectangular frame
		std::string attachNodePath;    // Empty = attach relative to "Weapon" or primary scope node
		std::array<float, 3> localOffset{ 0.0f, 0.0f, 0.0f };
		std::array<float, 3> localRotation{ 0.0f, 0.0f, 0.0f }; // [Pitch, Yaw, Roll] fine-tuning in degrees (like TTS deltaRot)
		float innerRadius{ 1.70f };    // Circle radius, or half-width when isRectangular == true
		float innerHeight{ 0.0f };     // Half-height when isRectangular == true (<= 0 falls back to innerRadius)
		float outerRadius{ 2.15f };
		float tubeDepth{ 2.20f };

		[[nodiscard]] float EffectiveHalfWidth() const noexcept
		{
			return innerRadius > 0.1f ? innerRadius : 0.1f;
		}

		[[nodiscard]] float EffectiveHalfHeight() const noexcept
		{
			if (!isRectangular) {
				return EffectiveHalfWidth();
			}
			const float h = (innerHeight > 0.0f) ? innerHeight : innerRadius;
			return h > 0.1f ? h : 0.1f;
		}

		[[nodiscard]] float BoundingRadius() const noexcept
		{
			const float hw = EffectiveHalfWidth();
			if (!isRectangular) {
				return hw;
			}
			return std::hypot(hw, EffectiveHalfHeight());
		}
	};

	struct SubmeshCullRule
	{
		std::string nodePath;
		bool enabled{ true };
		bool enableBoreCylinder{ true };
		bool syncWithBuiltinEyepiece{ true };
		std::array<float, 3> localCenter{ 0.0f, 0.0f, 0.0f };
		std::array<float, 3> localAxis{ 0.0f, 1.0f, 0.0f };
		float boreRadius{ 1.72f };
		float boreRadiusScale{ 1.02f };
		float axialBack{ 8.0f };
		float axialForward{ 36.0f };
		float rimNormalThreshold{ 0.35f };
		std::vector<std::uint32_t> hiddenIslands;
		std::vector<std::uint32_t> hiddenTriangles;
		std::vector<std::uint32_t> protectedTriangles;
	};

	struct MeshRuleSettings
	{
		std::string carrierNodePath; // Selected weapon eyepiece glass BSTriShape (empty if using builtinEyepiece or Legacy 2D)
		std::string anchorNodePath;  // Optional custom optical center node (defaults to carrierNodePath or builtinEyepiece center)
		std::vector<std::string> hideNodePaths; // Hidden only when main scope is actively rendering
		std::vector<MeshTransformOverride> transformOverrides;
		std::vector<SubmeshCullRule> submeshCullRules; // Triangle-level filtered IB culling for monolithic merged scopes
		BuiltinEyepieceSettings builtinEyepiece{};
		bool respectSTS{ false }; // Backward-compat: true = UsingSTS (do not auto-cull STS ScopeNormal)
	};

	struct StanceRuleSettings
	{
		std::string requireAnimFlavorKeyword; // e.g., Magnifier ON keyword ("QMW_AnimsQBZ191M_on")
		std::vector<std::string> additionalWeaponKeywords; // Legacy AdditionalKeywords compatibility
		std::vector<std::string> forbidPlayerKeywords;     // Per-scope side-aim / magnifier-OFF keywords
		std::string requireAnimGraphBoolVar;
		bool requireAnimGraphBoolValue{ true };
		bool enableGeometricSafetyLock{ false };
		float baselineRollDegrees{ 0.0f };   // 0 = upright optic; ~ +/-45 = 45-degree canted secondary optic
		float maxRollDegrees{ 24.0f };
		float maxOffAxisDegrees{ 20.0f };
		bool useEyeboxCylinderGate{ false }; // Physical radial eyebox cylinder intersection in fp3D space
		float eyeboxSelectionScale{ 1.45f }; // Multiplier on physical ocular radius (enter ~0.82*k*R, exit ~1.15*k*R)
	};

	struct ParallaxConfig
	{
		float radius{ 0.95f };
		float relativeFogRadius{ 0.25f };
		float scopeSwayAmount{ 1.20f };
		float maxTravel{ 1.50f };
	};

	struct OpticsSettings
	{
		bool legacy2DMode{ false };
		bool isCircle{ true };
		bool useLocalUvMask{ false };
		bool nightVisionCapable{ false };
		bool disableDuringBolt{ false };
		bool scaleReticleWithZoom{ false };
		bool chromaticAberration{ true };

		// Thermal Vision (LWIR microbolometer + dual-depth actor signature pipeline)
		static constexpr int kThermalPaletteCount = 5;    // 0=White-Hot, 1=Black-Hot, 2=Ironbow, 3=Amber, 4=Red-Alert Fusion
		static constexpr int kThermalSensorGridCount = 3; // 0=640x480 HD, 1=384x288 Tactical, 2=Native
		bool thermalCapable{ false };
		bool thermalDefaultOn{ false };
		int thermalPalette{ 0 };
		int thermalSensorGrid{ 0 };
		float thermalContrast{ 1.15f };
		float thermalNoise{ 0.035f };
		float thermalHalo{ 0.35f };
		float thermalSharpness{ 0.55f };
		float thermalCoolingSeconds{ 25.0f };
		bool thermalNucShutter{ false };
		float thermalOutlineStrength{ 0.0f };

		std::uint32_t enterDelayMs{ 15 };
		std::uint32_t enterFadeMs{ 75 };
		std::uint32_t exitFadeMs{ 85 };
		float minZoom{ 2.0f };
		float maxZoom{ 6.0f };
		float initialZoom{ 2.0f };

		std::string reticleTexturePath;
		float reticleSize{ 4.0f };
		std::array<float, 2> reticleOffset{ 0.0f, 0.0f };

		float nvIntensity{ 2.5f };
		float chromaticStrength{ 0.004f };
		float sphericalDistortion{ 0.0f };
		float vignetteStrength{ 0.25f };
		float lensRadiusUV{ 0.19f };
		float camDepth{ 1.0f };
		float fovAdjust{ 0.0f };

		bool enableZMove{ false };
		float baseWeaponPos{ 0.0f };
		float zMovePercentage{ 0.0f };

		std::array<float, 2> positionOffset{ 0.0f, 0.0f };
		std::array<float, 2> oriPositionOffset{ 0.0f, 0.0f };
		std::array<float, 2> size{ 360.0f, 360.0f };
		std::array<float, 2> oriSize{ 360.0f, 360.0f };
		std::array<float, 4> rectSize{ 0.35f, 0.25f, 0.65f, 0.75f };

		ParallaxConfig parallax{};
	};

	enum class ZoomOffsetMode : std::uint8_t
	{
		kAbsolute = 0,      // Overwrite cameraOffset = {offsetX, offsetY, offsetZ} (backward-compat default for saved JSONs)
		kRelativeDelta = 1  // cameraOffset = nativeInstanceOffset + {offsetX, offsetY, offsetZ} (riser & cross-weapon safe)
	};

	struct ZoomDataSettings
	{
		bool enableOverwrite{ false };
		bool suppressVanillaScopeMenu{ true };
		ZoomOffsetMode offsetMode{ ZoomOffsetMode::kAbsolute };
		float fovMult{ 1.15f };
		float offsetX{ 0.0f };
		float offsetY{ 0.0f };
		float offsetZ{ 0.0f };
	};

	struct OpticChannelConfig
	{
		std::string label;
		MeshRuleSettings meshRules{};
		StanceRuleSettings stanceRules{};
		OpticsSettings optics{};
		ZoomDataSettings zoomData{};
	};

	struct OpticChannelView
	{
		MeshRuleSettings& meshRules;
		StanceRuleSettings& stanceRules;
		OpticsSettings& optics;
		ZoomDataSettings& zoomData;
	};

	struct ConstOpticChannelView
	{
		const MeshRuleSettings& meshRules;
		const StanceRuleSettings& stanceRules;
		const OpticsSettings& optics;
		const ZoomDataSettings& zoomData;
	};

	struct ScopeConfig
	{
		static constexpr std::size_t kMaxChannels = 8;

		int schemaVersion{ 2 }; // 2 = Modern ESP-free/STS-free, 1 = Legacy FTS_* keyword patch
		std::string displayName;
		std::string sourceFilePath;
		bool overrideTts{ false }; // Explicit coexistence override: take ownership even when TrueThroughScope also matches

		// Modern v2 ESP-free identity (target WEAP or sight OMOD + optional attachment match)
		FormIdentity targetForm{};
		ScopeMatch match{};

		// Legacy v1 FTS_* keyword identity (preserved for full backward compatibility)
		std::string legacyKeywordEditorID;

		// Channel 0 (Primary Optic) — kept flat at top level for v1/v2 backward compatibility
		std::string primaryChannelLabel;
		MeshRuleSettings meshRules{};
		StanceRuleSettings stanceRules{};
		OpticsSettings optics{};
		ZoomDataSettings zoomData{};

		// Optional secondary / combo optic channels (Channels 1.N: 45-deg canted sight, Top Piggyback RMR, Coaxial 1x/4x)
		std::vector<OpticChannelConfig> extraChannels;

		[[nodiscard]] std::size_t GetChannelCount() const noexcept { return 1u + extraChannels.size(); }

		[[nodiscard]] OpticChannelView GetChannel(std::size_t idx) noexcept
		{
			if (idx == 0 || extraChannels.empty()) {
				return { meshRules, stanceRules, optics, zoomData };
			}
			auto& extra = extraChannels[std::min(idx - 1u, extraChannels.size() - 1u)];
			return { extra.meshRules, extra.stanceRules, extra.optics, extra.zoomData };
		}

		[[nodiscard]] ConstOpticChannelView GetChannel(std::size_t idx) const noexcept
		{
			if (idx == 0 || extraChannels.empty()) {
				return { meshRules, stanceRules, optics, zoomData };
			}
			const auto& extra = extraChannels[std::min(idx - 1u, extraChannels.size() - 1u)];
			return { extra.meshRules, extra.stanceRules, extra.optics, extra.zoomData };
		}

		[[nodiscard]] std::string& GetChannelLabel(std::size_t idx) noexcept
		{
			if (idx == 0 || extraChannels.empty()) {
				return primaryChannelLabel;
			}
			return extraChannels[std::min(idx - 1u, extraChannels.size() - 1u)].label;
		}

		[[nodiscard]] const std::string& GetChannelLabel(std::size_t idx) const noexcept
		{
			if (idx == 0 || extraChannels.empty()) {
				return primaryChannelLabel;
			}
			return extraChannels[std::min(idx - 1u, extraChannels.size() - 1u)].label;
		}

		[[nodiscard]] bool IsModernEspFree() const noexcept { return targetForm.Valid(); }
		[[nodiscard]] bool IsLegacyKeywordPatch() const noexcept { return !IsModernEspFree() && !legacyKeywordEditorID.empty(); }

		[[nodiscard]] std::string ConfigKey() const
		{
			if (IsModernEspFree()) {
				return targetForm.Key() + match.Key();
			}
			auto key = "legacy:" + legacyKeywordEditorID + "|" + stanceRules.requireAnimFlavorKeyword;
			auto keywords = stanceRules.additionalWeaponKeywords;
			std::sort(keywords.begin(), keywords.end());
			const auto end = std::unique(keywords.begin(), keywords.end());
			for (auto it = keywords.begin(); it != end; ++it) {
				key += std::format("|{}:{}", it->size(), *it);
			}
			return key;
		}
	};

	// Normalized Legacy 2D screen-space aperture parameters (in isotropic vertical-height UV space).
	struct Legacy2DRectUV
	{
		float centerOffsetX{ 0.0f };
		float centerOffsetY{ 0.0f };
		float widthUV{ 0.35f };
		float heightUV{ 0.35f };
	};

	// Converts legacy v1 LegacyMode=true `rectSize` ({left, top, right, bottom} in [0.1000] or [0.1] UV)
	// and `size` ({widthPx, heightPx}) into isotropic width/height + center offset for ScopeLegacy_PS.hlsl.
	[[nodiscard]] inline Legacy2DRectUV ComputeLegacy2DRectUV(
		const OpticsSettings& optics,
		float refVerticalHeightPx = 1080.0f) noexcept
	{
		Legacy2DRectUV out{};
		const float refH = (refVerticalHeightPx > 1.0f) ? refVerticalHeightPx : 1080.0f;

		const float rawL = optics.rectSize[0];
		const float rawT = optics.rectSize[1];
		const float rawR = optics.rectSize[2];
		const float rawB = optics.rectSize[3];
		const bool isMilliScale = (rawL > 1.5f || rawT > 1.5f || rawR > 1.5f || rawB > 1.5f);
		const float scale = isMilliScale ? (1.0f / 1000.0f) : 1.0f;
		const float l = rawL * scale;
		const float t = rawT * scale;
		const float r = rawR * scale;
		const float b = rawB * scale;

		const bool hasValidBounds = (r > l + 1e-3f) && (b > t + 1e-3f);
		if (hasValidBounds) {
			out.widthUV = r - l;
			out.heightUV = b - t;
			out.centerOffsetX = (l + r) * 0.5f - 0.5f;
			out.centerOffsetY = (t + b) * 0.5f - 0.5f;
		} else {
			out.widthUV = (optics.size[0] > 1.0f) ? (optics.size[0] / refH) : (optics.size[0] > 0.05f ? optics.size[0] : 0.35f);
			out.heightUV = (optics.size[1] > 1.0f) ? (optics.size[1] / refH) : out.widthUV;
		}
		if (out.widthUV < 0.04f) out.widthUV = 0.04f;
		if (out.widthUV > 1.50f) out.widthUV = 1.50f;
		if (out.heightUV < 0.04f) out.heightUV = 0.04f;
		if (out.heightUV > 1.50f) out.heightUV = 1.50f;
		return out;
	}

	// Helper to normalize legacy v1 FTS_* optics/UV/parallax units when upgrading a v1 patch to v2 ESP-free JSON.
	inline void NormalizeLegacyV1OpticsForV2Upgrade(ScopeConfig& cfg) noexcept
	{
		if (!cfg.optics.legacy2DMode && !cfg.meshRules.builtinEyepiece.enabled && cfg.meshRules.carrierNodePath.empty()) {
			cfg.optics.useLocalUvMask = true;
			cfg.optics.positionOffset[0] /= 1000.0f;
			cfg.optics.positionOffset[1] /= 1000.0f;
			if (cfg.optics.isCircle) {
				const float localDiam = (cfg.optics.size[0] > 1.0f)
					? (cfg.optics.size[0] / 1000.0f)
					: (cfg.optics.size[0] > 0.75f ? cfg.optics.size[0] : 0.75f);
				cfg.optics.rectSize = { localDiam, 0.0f, 1.0f, 1.0f };
			} else {
				for (float& v : cfg.optics.rectSize) {
					if (v > 1.5f) {
						v /= 1000.0f;
					}
				}
			}
		}
		if (cfg.optics.parallax.relativeFogRadius > 2.0f) {
			const float denom = cfg.optics.parallax.relativeFogRadius > 0.1f ? cfg.optics.parallax.relativeFogRadius : 0.1f;
			float normR = (cfg.optics.parallax.radius / denom) * 3.2f;
			if (normR < 0.75f) normR = 0.75f;
			if (normR > 1.60f) normR = 1.60f;
			cfg.optics.parallax.radius = normR;
			cfg.optics.parallax.relativeFogRadius = 0.25f;
			cfg.optics.parallax.scopeSwayAmount = 1.20f;
			float maxT = cfg.optics.parallax.maxTravel * 0.2f;
			if (maxT < 0.5f) maxT = 0.5f;
			if (maxT > 3.0f) maxT = 3.0f;
			cfg.optics.parallax.maxTravel = maxT;
		}
		cfg.schemaVersion = 2;
		cfg.sourceFilePath.clear();
	}

	struct GlobalConfig
	{
		std::string language{ "auto" };
		int guiKey{ 117 };     // VK_F6
		int nvKey{ 78 };       // 'N'
		int comboNVKey{ -1 };  // -1 = None, 160 = LShift, 162 = LCtrl, 164 = LAlt
		int thermalPaletteKey{ 66 };      // 'B'
		int comboThermalPaletteKey{ -1 }; // -1 = None, 160 = LShift, 162 = LCtrl, 164 = LAlt
		bool enableRenderBeforeUI{ true };
		bool autoForceAdsInWorkbench{ false };
		bool open3DPreviewByDefault{ false };
		std::vector<std::string> globalSideAimKeywords{
			"an_45d",
			"an_45d_bolt",
			"AnimsXM2010_scopeKH45",
			"AnimsXM2010_scopeKM",
			"AnimsAX50_scopeKH45",
			"AX50_toounScope_K",
			"AX50_toounScope_L",
			"AnimsAX50_scopeK",
			"Tull_SideAim"
		};
	};
}
