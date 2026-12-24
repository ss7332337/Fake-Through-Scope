#pragma once

#include "foundation/AdsTransitionMath.h"
#include "foundation/ScopeConfig.h"
#include "foundation/ThermalNucMath.h"
#include "foundation/ZoomOpticsMath.h"
#include "rendering/ScopeRenderer.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace FTS::Gameplay
{
	struct EquippedWeaponContext;

	enum class EditorMeshActionType : std::uint8_t
	{
		kNone = 0,
		kFindOverlappingSiblings,
		kSnapProceduralDiscToMesh,
		kPunchMonolithicBoreOnMesh,
		kSnapEyepieceToSightline
	};

	struct EditorMeshActionRequest
	{
		EditorMeshActionType type{ EditorMeshActionType::kNone };
		std::size_t channelIndex{ 0 };
		std::string targetMeshPath;
		bool isGlassOrEffectMesh{ false };
		std::uint64_t generation{};
		Foundation::ScopeConfig draftSnapshot{};
	};

	struct StanceDiagnostics
	{
		bool inGame{ false };
		bool hasConfig{ false };
		bool isFirstPerson{ false };
		bool isInADS{ false };
		bool blockedByMenu{ false };
		bool blockedByBolt{ false };
		bool blockedBySideAimKeyword{ false };
		bool blockedByAnimFlavor{ false };
		bool blockedByGeometricLock{ false };
		bool delaySatisfied{ false };
		bool scopeActive{ false };
		Foundation::ScopeAdsPhase adsPhase{ Foundation::ScopeAdsPhase::kHipfire };
		float transitionAlpha{ 0.0f };
		float cameraOffsetBlend{ 0.0f };

		std::uint32_t activeChannelIndex{ 0 };
		std::uint32_t totalChannels{ 1 };
		float currentRollDegrees{ 0.0f };
		float currentSignedRollDegrees{ 0.0f };
		float currentDeltaRollDegrees{ 0.0f };
		bool calibratedSignedRoll{ false };
		float currentOffAxisDegrees{ 0.0f };
		float currentRadialMissUnits{ 0.0f };
		float currentEyeboxEnterUnits{ 0.0f };
		float currentEyeboxExitUnits{ 0.0f };
		float currentZoom{ 1.0f };
		float effectiveShaderZoom{ 1.0f };
		float effectiveLensRadiusUV{ 0.19f };
		float liveWorldFovDegrees{ 80.0f };
		float liveFirstPersonFovDegrees{ 80.0f };
		bool nightVisionEnabled{ false };
		bool thermalVisionEnabled{ false };
		int activeThermalPalette{ 0 };
	};

	enum class ActiveVisionMode : std::uint8_t
	{
		kNone = 0,
		kNightVision = 1,
		kThermal = 2
	};

	class ScopeStanceMachine
	{
	public:
		static ScopeStanceMachine& Get() noexcept;

		void TickMainThread();
		void SetInGame(bool inGame) noexcept;

		// Input events: mouse wheel variable magnification & Night Vision single/combo hotkey
		[[nodiscard]] bool OwnsZoomWheelInput() const noexcept { return m_zoomInputOwnsWheel.load(std::memory_order_relaxed); }
		void AdjustZoomByWheel(float wheelSteps) noexcept;
		void SetTargetMagnification(float requestedZoom) noexcept;
		void SetNightVisionActive(bool enabled) noexcept;
		void SetThermalVisionActive(bool enabled, int paletteOverride = -1) noexcept;
		void CycleThermalPalette() noexcept;
		[[nodiscard]] bool IsThermalVisionActive() const noexcept
		{
			return m_visionMode.load(std::memory_order_relaxed) == static_cast<std::uint8_t>(ActiveVisionMode::kThermal);
		}
		[[nodiscard]] int GetThermalPaletteOffset() const noexcept
		{
			return m_thermalPaletteOffset.load(std::memory_order_relaxed);
		}
		// True when an active lens owns a wheel event in this queue.
		[[nodiscard]] bool ProcessInputQueue(const RE::InputEvent* queueHead) noexcept;
		void OnWeaponOrConfigChanged(const Foundation::ScopeConfig* config, bool switched = false) noexcept;

		// Authoring Workbench draft preview support (thread-safe immutable shared_ptr snapshots)
		void SetAuthoringDraft(std::optional<Foundation::ScopeConfig> draft, std::uint64_t generation = 0);
		[[nodiscard]] bool HasAuthoringDraft() const noexcept;
		[[nodiscard]] std::shared_ptr<const Foundation::ScopeConfig> GetAuthoringDraftSnapshot() const noexcept;
		[[nodiscard]] std::shared_ptr<const Foundation::ScopeConfig> GetEffectiveConfig(
			const EquippedWeaponContext& equipment) const noexcept;

		// Queue Visual Mesh Picker & Sub-mesh Island hover highlight from UI/Present thread to be applied safely on Game Main Thread.
		void SetPendingEditorHoverPath(std::string path);
		void SetPendingEditorHoverIsland(std::string nodePath, std::int32_t islandId);

		// Queue live NiNode mesh inspection/mutating actions from ImGui (Present thread) to execute safely on Game Main Thread.
		void QueueEditorMeshAction(EditorMeshActionRequest request);
		[[nodiscard]] std::optional<Foundation::ScopeConfig> ConsumeCompletedEditorDraftUpdate(std::uint64_t generation);

		void SetForceAimInEditor(bool forceAim) noexcept { m_forceAimInEditor.store(forceAim, std::memory_order_relaxed); }
		[[nodiscard]] bool IsForceAimInEditor() const noexcept { return m_forceAimInEditor.load(std::memory_order_relaxed); }
		void SetEditorPreviewChannelOverride(std::int32_t channelIdx) noexcept { m_editorPreviewChannelOverride.store(channelIdx, std::memory_order_relaxed); }
		[[nodiscard]] std::size_t GetActiveChannelIndex() const noexcept { return m_activeChannelIndexAtomic.load(std::memory_order_relaxed); }

		[[nodiscard]] StanceDiagnostics GetDiagnostics() const noexcept;

	private:
		ScopeStanceMachine() = default;

		struct CachedChannelRuntime
		{
			std::vector<const RE::BGSKeyword*> forbidKeywords;
			bool hasRequireFlavorKeyword{ false };
			const RE::BGSKeyword* requireFlavorKeyword{ nullptr };
			RE::NiPointer<RE::BSTriShape> carrierShape;
			RE::NiPointer<RE::NiAVObject> anchorNode;
			RE::NiPointer<RE::NiAVObject> builtinAttachNode;
			bool hasExplicitSightAnchor{ false };
		};

		bool IsBlockingMenuOpen() const;
		void RefreshChannelCachesIfNeeded(const Foundation::ScopeConfig* cfg, RE::NiNode* weaponNode);
		[[nodiscard]] bool HasActorOrWeaponKeyword(
			RE::PlayerCharacter* player,
			const EquippedWeaponContext& weapCtx,
			const RE::BGSKeyword* kw) const noexcept;
		bool IsGlobalSideAimKeywordActive(RE::PlayerCharacter* player, const EquippedWeaponContext& weapCtx) const;
		bool IsChannelForbidKeywordActive(
			RE::PlayerCharacter* player,
			const EquippedWeaponContext& weapCtx,
			std::size_t channelIdx) const;
		bool IsChannelAnimFlavorMatched(
			RE::PlayerCharacter* player,
			const EquippedWeaponContext& weapCtx,
			std::size_t channelIdx,
			const Foundation::StanceRuleSettings& stanceRules,
			int& outLayer1Specificity) const;

		mutable std::mutex m_draftMutex;
		std::shared_ptr<const Foundation::ScopeConfig> m_authoringDraft;

		mutable std::mutex m_hoverMutex;
		std::string m_pendingHoverPath;
		bool m_hoverPathDirty{ false };
		std::string m_pendingHoverIslandNodePath;
		std::int32_t m_pendingHoverIslandId{ -1 };

		std::uint64_t m_draftGeneration{};
		std::uint64_t m_draftRevision{};
		std::optional<EditorMeshActionRequest> m_pendingEditorAction;
		std::optional<Foundation::ScopeConfig> m_completedEditorDraft;

		mutable std::mutex m_diagMutex;
		StanceDiagnostics m_diagnostics{};

		// Cached resolved BGSKeyword* & per-channel NiAVObject* pointers (zero per-frame string lookups)
		bool m_builtinFrameworkKeywordsResolved{ false };
		std::vector<const RE::BGSKeyword*> m_builtinSideAimKeywords;
		std::uint64_t m_cachedGlobalKwGen{ 0 };
		std::vector<const RE::BGSKeyword*> m_cachedGlobalSideAimKeywords;
		const Foundation::ScopeConfig* m_cachedChannelConfigPtr{ nullptr };
		std::uintptr_t m_cachedChannelWeaponPtr{ 0 };
		std::vector<CachedChannelRuntime> m_cachedChannels;
		std::vector<Rendering::SubmeshFilterRequest> m_submeshRequests;

		std::atomic<bool> m_inGame{ false };
		std::atomic<bool> m_forceAimInEditor{ false };
		std::atomic<std::int32_t> m_editorPreviewChannelOverride{ -1 };
		std::atomic<std::size_t> m_activeChannelIndexAtomic{ 0 };
		std::atomic<std::uint8_t> m_visionMode{ static_cast<std::uint8_t>(ActiveVisionMode::kNone) };
		std::atomic<bool> m_activeChannelNvCapable{ false };
		std::atomic<bool> m_activeChannelThermalCapable{ false };
		std::atomic<bool> m_activeChannelThermalNuc{ false };
		std::atomic<int> m_thermalPaletteOffset{ 0 };
		std::atomic<int> m_thermalExplicitPaletteOverride{ -1 };
		std::atomic<bool> m_pendingNucTrigger{ false };
		std::atomic<bool> m_comboModifierHeld{ false };
		std::atomic<bool> m_comboThermalPaletteModifierHeld{ false };
		std::atomic<bool> m_zoomInputOwnsWheel{ false };
		std::atomic<int> m_pendingWheelMilliNotches{ 0 };
		std::atomic<float> m_targetZoom{ 2.0f };
		std::atomic<float> m_currentZoom{ 2.0f };

		Foundation::AdsTransitionController m_adsTransition{};
		Foundation::ZoomThrowLeverTracker m_zoomThrowLever{};
		Foundation::Thermal::ThermalNucController m_nucController{};
		std::chrono::steady_clock::time_point m_startClock{ std::chrono::steady_clock::now() };
		std::chrono::steady_clock::time_point m_lastFrameTick{};
		float m_cameraOffsetBlend{ 0.0f };
		float m_lastAdsFovAdjustTarget{ 0.0f };
		float m_smoothedEyeOffsetX{ 0.0f };
		float m_smoothedEyeOffsetY{ 0.0f };
		Foundation::Vec3 m_prevRelCamLocal{};
		bool m_hasPrevRelDir{ false };
		Foundation::Vec3 m_prevWeapCamLocal{};
		bool m_hasPrevWeapCamLocal{ false };
		bool m_prevInADS{ false };
		std::string m_lastBoundConfigKey;
		std::uint64_t m_opticGeneration{ 0 };
		std::array<float, Foundation::ScopeConfig::kMaxChannels> m_channelConfiguredInitZoom{};
		std::size_t m_activeChannelIndex{ 0 };
		std::array<float, Foundation::ScopeConfig::kMaxChannels> m_channelZoomMemory{ 2.0f, 1.5f, 1.5f, 1.5f, 1.5f, 1.5f, 1.5f, 1.5f };
		std::array<bool, Foundation::ScopeConfig::kMaxChannels> m_channelZoomInitialized{};

		// Bind-pose-invariant signed weapon roll axis calibration per weapon 3D instance
		std::uintptr_t m_calibratedRollWeaponPtr{ 0 };
		bool m_hasCalibratedWeaponUpAxis{ false };
		int m_weaponUpAxisIdx{ 2 };
		float m_weaponUpAxisSign{ 1.0f };

		Foundation::ZoomDataSettings m_lastAppliedZoomSettings{};
		bool m_hasAppliedZoomSettings{ false };
	};
}
