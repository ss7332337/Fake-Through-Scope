#pragma once
#include <chrono>

#include "compat/EngineCompat.h"
#include "foundation/ScopeConfig.h"
#include "foundation/ScopeVariant.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

namespace FTS::Gameplay
{
	struct AttachedModInfo
	{
		Foundation::FormIdentity identity{};
		std::string fullName;
		std::string editorID;
		bool isLikelyOptic{ false };
	};

	struct CandidateMeshEntry
	{
		std::string relativePath;
		std::string shortName;
		std::uint32_t numTriangles{ 0 };
		std::uint16_t numVertices{ 0 };
		float boundRadius{ 0.0f };
		float distanceToAimRay{ 999.0f };
		float forwardDepth{ 0.0f };
		bool hasAlphaOrEffect{ false };
		bool isLikelyCenterLens{ false };
		bool isOpticSubtree{ false };

		// Thread-safe 3D Preview snapshot (captured on Game Main Thread; keeps D3D11 buffers alive via ComPtr for Render Thread staging)
		Compat::TriShapeHardwareBinding hardwareBinding{};
		Microsoft::WRL::ComPtr<ID3D11Buffer> keepAliveVB;
		Microsoft::WRL::ComPtr<ID3D11Buffer> keepAliveIB;
		Foundation::Fo4Transform weaponSpaceTransform{};
		Foundation::Vec3 weaponSpaceBoundCenter{};
	};

	struct WeaponPreviewSpaceSnapshot
	{
		std::unordered_map<std::string, Foundation::Fo4Transform> nodeTransforms;
		Foundation::Vec3 baseCameraOriginInWeaponSpace{};
		Foundation::Vec3 camRightInWeaponSpace{ 1.0f, 0.0f, 0.0f };
		Foundation::Vec3 camFwdInWeaponSpace{ 0.0f, 1.0f, 0.0f };
		Foundation::Vec3 camUpInWeaponSpace{ 0.0f, 0.0f, 1.0f };
		bool valid{ false };
	};

	struct EquippedWeaponContext
	{
		std::uint64_t generation{ 0 };
		bool hasGun{ false };
		RE::TESObjectWEAP* weapon{ nullptr };
		RE::TESObjectWEAP::InstanceData* instanceData{ nullptr };
		RE::BSTSmartPointer<RE::TBO_InstanceData> instanceOwner{};

		Foundation::FormIdentity weaponIdentity{};
		std::string weaponName;
		std::vector<Foundation::FormIdentity> attachedModIds;
		std::vector<AttachedModInfo> attachedMods;

		std::shared_ptr<const Foundation::ScopeConfig> matchedConfig;
		std::shared_ptr<const Foundation::ScopeConfig> shadowedByTtsConfig;
		bool ttsAlsoMatched{ false };
		bool yieldedToTts{ false };

		RE::NiPointer<RE::NiAVObject> firstPersonRoot;
		RE::NiPointer<RE::NiNode> weaponNode;
		RE::NiPointer<RE::NiAVObject> cameraNode;
	};

	class WeaponStateTracker :
		public RE::BSTEventSink<RE::TESEquipEvent>,
		public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		static WeaponStateTracker& Get() noexcept;

		void InitializeEventSinks();
		void MarkDirty() noexcept { m_dirty.store(true, std::memory_order_release); }
		void ResetForGameLoad() noexcept;

		// Called on main thread tick: O(1) pointer-generation check when clean; resolves equipment & 3D nodes only when dirty or 3D rebuilt.
		const EquippedWeaponContext& RefreshOnMainThread();
		[[nodiscard]] EquippedWeaponContext GetSnapshot() const;

		// Bolt-action cycling & iron-sights state driven by BSAnimationGraphEvent tags
		[[nodiscard]] bool IsBoltCycling() const noexcept;
		void ClearBoltCycling() const noexcept
		{
			m_boltCycling.store(false, std::memory_order_relaxed);
			m_boltAwaitEject.store(false, std::memory_order_relaxed);
			m_boltStartTick.store(0, std::memory_order_relaxed);
		}
		[[nodiscard]] bool IsAnimGraphSighted() const noexcept { return m_animGraphSighted.load(std::memory_order_relaxed); }

		// Build sorted candidate mesh list for the in-game Visual Mesh Picker (center blockers ranked first).
		// Must only be called on the Game Main Thread; UI / Present threads should use RequestCandidateMeshRefresh + GetCachedCandidateMeshes.
		[[nodiscard]] std::vector<CandidateMeshEntry> EnumerateCandidateWeaponMeshes() const;
		void RequestCandidateMeshRefresh() noexcept { m_meshRefreshRequested.store(true, std::memory_order_release); }
		[[nodiscard]] std::vector<CandidateMeshEntry> GetCachedCandidateMeshes(std::uint64_t* outGeneration = nullptr) const;
		[[nodiscard]] WeaponPreviewSpaceSnapshot GetCachedPreviewSpaceSnapshot() const;
		[[nodiscard]] std::uint64_t GetCachedCandidateMeshGeneration() const noexcept { return m_meshCacheGen.load(std::memory_order_acquire); }

		// Find overlapping transparent/effect meshes near a chosen carrier mesh (mitigates Risk R7 double-reticle ghosting).
		[[nodiscard]] std::vector<std::string> FindOverlappingTransparentSiblings(std::string_view carrierRelativePath) const;

		// Event sinks
		RE::BSEventNotifyControl ProcessEvent(
			const RE::TESEquipEvent& event,
			RE::BSTEventSource<RE::TESEquipEvent>* source) override;
		RE::BSEventNotifyControl ProcessEvent(
			const RE::MenuOpenCloseEvent& event,
			RE::BSTEventSource<RE::MenuOpenCloseEvent>* source) override;

		// Animation graph hook callback
		void OnPlayerAnimationGraphEvent(const RE::BSAnimationGraphEvent& event);

	private:
		WeaponStateTracker() = default;

		void ResolveEquippedWeaponAndConfig(RE::PlayerCharacter* player);
		void ResolveFirstPersonNodes(RE::PlayerCharacter* player);
		std::shared_ptr<const Foundation::ScopeConfig> MatchLegacyKeywordConfig(
			RE::PlayerCharacter* player,
			RE::TESObjectWEAP::InstanceData* instance) const;

		mutable std::mutex m_mutex;
		EquippedWeaponContext m_ctx{};

		mutable std::mutex m_meshCacheMutex;
		std::vector<CandidateMeshEntry> m_cachedCandidateMeshes;
		mutable WeaponPreviewSpaceSnapshot m_cachedPreviewSpace{};
		std::atomic<std::uint64_t> m_meshCacheGen{ 0 };
		std::atomic<bool> m_meshRefreshRequested{ false };

		std::atomic<bool> m_dirty{ true };
		mutable std::atomic<bool> m_boltCycling{ false };
		std::atomic<bool> m_animGraphSighted{ false };
		mutable std::atomic<bool> m_boltAwaitEject{ false };
		mutable std::atomic<std::uint64_t> m_boltStartTick{ 0 };
		bool m_sinksRegistered{ false };

		std::uint64_t m_equipmentGeneration{ 0 };
		std::chrono::steady_clock::time_point m_nextEquipmentProbe{};
		std::uintptr_t m_lastFirstPerson3DPtr{ 0 };
		std::uintptr_t m_lastWeaponNodePtr{ 0 };
		std::uintptr_t m_lastInstancePtr{ 0 };
	};
}
