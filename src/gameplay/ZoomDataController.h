#pragma once

#include "foundation/ScopeConfig.h"
#include <mutex>

namespace FTS::Gameplay
{
	// Safely manages transient ZoomData overrides, null ZoomData synthesis, and vanilla ScopeMenu / kHasScope suppression.
	// Guarantees atomic rollback on weapon change, unequip, or game reload so shared BGSZoomData forms are never leaked or polluted.
	class ZoomDataController
	{
	public:
		static ZoomDataController& Get() noexcept;

		void ApplyForActiveWeapon(
			RE::TESObjectWEAP::InstanceData* instanceData,
			const Foundation::ZoomDataSettings& settings,
			bool suppressVanillaOverlay);

		void SuspendForExternalStance(
			RE::TESObjectWEAP::InstanceData* instanceData,
			bool suppressVanillaOverlay);

		void RestoreScopeWheelFov() noexcept;
		void RestoreOriginal() noexcept;

		[[nodiscard]] bool ReadCurrentLiveZoom(
			RE::TESObjectWEAP::InstanceData* instanceData,
			Foundation::ZoomDataSettings& outValues) const noexcept;
		[[nodiscard]] bool IsActive() const noexcept
		{
			std::lock_guard lock(m_mutex);
			return m_active && !m_suspendedForExternalStance;
		}
		[[nodiscard]] std::uintptr_t GetSyntheticZoomFormAddress() const noexcept
		{
			return reinterpret_cast<std::uintptr_t>(m_syntheticZoomStorage);
		}


	private:
		ZoomDataController() = default;
		void RestoreOriginalLocked() noexcept;
		[[nodiscard]] RE::BGSZoomData* PrepareTransientZoomFormLocked(const RE::BGSZoomData* templateForm) noexcept;

		mutable std::mutex m_mutex;
		RE::BSTSmartPointer<RE::TBO_InstanceData> m_boundInstanceOwner;
		RE::TESObjectWEAP::InstanceData* m_boundInstance{ nullptr };
		RE::BGSZoomData* m_originalZoomForm{ nullptr };
		RE::BGSZoomData::Data m_originalZoomData{};
		RE::TESImageSpaceModifier* m_originalIsMod{ nullptr };
		bool m_hadOriginalHasScopeFlag{ false };
		bool m_usingSynthesizedZoomForm{ false };
		bool m_active{ false };
		bool m_suspendedForExternalStance{ false };
		RE::BGSZoomData::Data m_lastWrittenSynthZoomData{};
		Foundation::ZoomDataSettings m_lastAppliedSettings{};
		bool m_lastSuppressOverlay{ false };
		bool m_hasAppliedState{ false };

		// Managed transient BGSZoomData storage for iron-sight / reflex weapons whose instanceData->zoomData == nullptr.
		alignas(RE::BGSZoomData) std::byte m_syntheticZoomStorage[sizeof(RE::BGSZoomData)]{};
	};
}
