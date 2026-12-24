#include "gameplay/ZoomDataController.h"
#include "compat/EngineCompat.h"
#include "foundation/ScopeCoexistenceAbi.h"

#include <cmath>
#include <cstring>

namespace FTS::Gameplay
{
	namespace
	{
		[[nodiscard]] bool ZoomDataEquals(const RE::BGSZoomData::Data& a, const RE::BGSZoomData::Data& b) noexcept
		{
			return std::abs(a.fovMult - b.fovMult) <= 1e-4f &&
			       std::abs(a.cameraOffset.x - b.cameraOffset.x) <= 1e-4f &&
			       std::abs(a.cameraOffset.y - b.cameraOffset.y) <= 1e-4f &&
			       std::abs(a.cameraOffset.z - b.cameraOffset.z) <= 1e-4f;
		}
	}

	ZoomDataController& ZoomDataController::Get() noexcept
	{
		static ZoomDataController instance;
		return instance;
	}

	RE::BGSZoomData* ZoomDataController::PrepareTransientZoomFormLocked(const RE::BGSZoomData* templateForm) noexcept
	{
		std::memset(m_syntheticZoomStorage, 0, sizeof(m_syntheticZoomStorage));

		// Populate a valid BGSZoomData vtable pointer (from templateForm, an existing loaded BGSZoomData form,
		// or CommonLibF4-AIO VTABLE::BGSZoomData) so any virtual call on instanceData->zoomData never dereferences null.
		std::uintptr_t vtablePtr = 0;
		if (templateForm) {
			std::memcpy(&vtablePtr, templateForm, sizeof(vtablePtr));
		}
		if (vtablePtr == 0) {
			if (auto* dh = RE::TESDataHandler::GetSingleton()) {
				const auto& zoomForms = dh->GetFormArray<RE::BGSZoomData>();
				for (const auto* existing : zoomForms) {
					if (existing) {
						std::memcpy(&vtablePtr, existing, sizeof(vtablePtr));
						if (vtablePtr != 0) {
							break;
						}
					}
				}
			}
		}
		if (vtablePtr == 0) {
			REL::Relocation<std::uintptr_t> vtbl{ RE::BGSZoomData::VTABLE[0] };
			vtablePtr = vtbl.address();
		}
		if (vtablePtr != 0) {
			std::memcpy(m_syntheticZoomStorage, &vtablePtr, sizeof(vtablePtr));
		}

		auto* synth = reinterpret_cast<RE::BGSZoomData*>(m_syntheticZoomStorage);
		synth->formType = RE::ENUM_FORM_ID::kZOOM;
		if (templateForm) {
			synth->zoomData = templateForm->zoomData;
			synth->isMod = templateForm->isMod;
		} else {
			synth->zoomData.fovMult = 1.0f;
			synth->isMod = nullptr;
		}
		return synth;
	}

	void ZoomDataController::RestoreOriginalLocked() noexcept
	{
		if (!m_active) {
			return;
		}

		if (m_boundInstanceOwner && m_boundInstance) {
			auto* synth = reinterpret_cast<RE::BGSZoomData*>(m_syntheticZoomStorage);
			if (m_boundInstance->zoomData == synth) {
				m_boundInstance->zoomData = m_originalZoomForm;
			}
			if (m_hadOriginalHasScopeFlag) {
				m_boundInstance->flags.set(RE::WEAPON_FLAGS::kHasScope);
			}
		}

		m_boundInstance = nullptr;
		m_boundInstanceOwner.reset();
		m_originalZoomForm = nullptr;
		m_originalZoomData = {};
		m_originalIsMod = nullptr;
		m_hadOriginalHasScopeFlag = false;
		m_usingSynthesizedZoomForm = false;
		m_active = false;
		m_suspendedForExternalStance = false;
		m_lastWrittenSynthZoomData = {};
		m_lastAppliedSettings = {};
		m_lastSuppressOverlay = false;
		m_hasAppliedState = false;
	}

	void ZoomDataController::ApplyForActiveWeapon(
		RE::TESObjectWEAP::InstanceData* instanceData,
		const Foundation::ZoomDataSettings& settings,
		bool suppressVanillaOverlay)
	{
		std::lock_guard lock(m_mutex);

		if (!instanceData) {
			RestoreOriginalLocked();
			return;
		}

		auto* synth = reinterpret_cast<RE::BGSZoomData*>(m_syntheticZoomStorage);

		// If bound instance changed, roll back previous weapon's ZoomData & flags first.
		if (m_active && m_boundInstance != instanceData) {
			RestoreOriginalLocked();
		}

		const bool initialBind = !m_active;

		// Snapshot baseline on first bind to this weapon instance
		if (!m_active) {
			m_boundInstance = instanceData;
			m_boundInstanceOwner.reset(instanceData);
			m_originalZoomForm = (instanceData->zoomData != synth) ? instanceData->zoomData : nullptr;
			m_hadOriginalHasScopeFlag = instanceData->flags.all(RE::WEAPON_FLAGS::kHasScope);
			m_usingSynthesizedZoomForm = false;

			if (m_originalZoomForm) {
				m_originalZoomData = m_originalZoomForm->zoomData;
				float ttsOrigFov = 0.0f;
				float ttsOrigOffset[3]{};
				if (ScopeCoexistence::QueryPeerTtsOriginalZoomData(m_originalZoomForm, ttsOrigFov, ttsOrigOffset)) {
					m_originalZoomData.fovMult = ttsOrigFov;
					m_originalZoomData.cameraOffset = { ttsOrigOffset[0], ttsOrigOffset[1], ttsOrigOffset[2] };
				}
				m_originalIsMod = m_originalZoomForm->isMod;
			} else {
				m_originalZoomData = {};
				m_originalIsMod = nullptr;
			}
			m_active = true;
			m_hasAppliedState = false;
		} else if (instanceData->zoomData != synth && instanceData->zoomData != m_originalZoomForm) {
			// Engine externally replaced instanceData->zoomData (e.g. Weapons Workbench OMOD swap): refresh baseline.
			m_originalZoomForm = instanceData->zoomData;
			if (m_originalZoomForm) {
				m_originalZoomData = m_originalZoomForm->zoomData;
				float ttsOrigFov = 0.0f;
				float ttsOrigOffset[3]{};
				if (ScopeCoexistence::QueryPeerTtsOriginalZoomData(m_originalZoomForm, ttsOrigFov, ttsOrigOffset)) {
					m_originalZoomData.fovMult = ttsOrigFov;
					m_originalZoomData.cameraOffset = { ttsOrigOffset[0], ttsOrigOffset[1], ttsOrigOffset[2] };
				}
				m_originalIsMod = m_originalZoomForm->isMod;
			} else {
				m_originalZoomData = {};
				m_originalIsMod = nullptr;
			}
			m_usingSynthesizedZoomForm = false;
			m_hasAppliedState = false;
		}

		// Suppress vanilla 2D black-screen ScopeMenu and forced 1stPerson3D culling
		if (suppressVanillaOverlay) {
			if (m_hadOriginalHasScopeFlag) {
				instanceData->flags.reset(RE::WEAPON_FLAGS::kHasScope);
			}
			Compat::CloseScopeMenuIfOpen(initialBind);
		} else {
			if (m_hadOriginalHasScopeFlag) {
				instanceData->flags.set(RE::WEAPON_FLAGS::kHasScope);
			}
		}

		// Always use our cloned transient BGSZoomData storage whenever modifying zoomData, suppressing vanilla
		// overlays, or isolating an FTS weapon's zoomData from external side-aim DLLs (SideAim.dll / TullFramework.dll)
		// so shared global BGSZoomData TESForms in TESDataHandler are never mutated.
		// Only initialize/write on state transitions or parameter edits (never memset live storage every frame).
		const bool needTransientZoom =
			(m_originalZoomForm != nullptr) ||
			settings.enableOverwrite;

		const bool resumingFromSuspend = m_suspendedForExternalStance;
		m_suspendedForExternalStance = false;

		const bool settingsChanged =
			resumingFromSuspend ||
			!m_hasAppliedState ||
			m_lastSuppressOverlay != suppressVanillaOverlay ||
			m_lastAppliedSettings.enableOverwrite != settings.enableOverwrite ||
			m_lastAppliedSettings.offsetMode != settings.offsetMode ||
			std::abs(m_lastAppliedSettings.fovMult - settings.fovMult) > 1e-4f ||
			std::abs(m_lastAppliedSettings.offsetX - settings.offsetX) > 1e-4f ||
			std::abs(m_lastAppliedSettings.offsetY - settings.offsetY) > 1e-4f ||
			std::abs(m_lastAppliedSettings.offsetZ - settings.offsetZ) > 1e-4f;

		if (needTransientZoom) {
			const bool needInit = !m_usingSynthesizedZoomForm;
			auto* transient = needInit ? PrepareTransientZoomFormLocked(m_originalZoomForm) : synth;
			if (needInit || settingsChanged || instanceData->zoomData != synth) {
				if (m_originalZoomForm) {
					transient->zoomData = m_originalZoomData;
					transient->isMod = m_originalIsMod;
				}
				if (suppressVanillaOverlay) {
					transient->isMod = nullptr;
				}
				if (settings.enableOverwrite) {
					transient->zoomData.fovMult = settings.fovMult;
					if (settings.offsetMode == Foundation::ZoomOffsetMode::kRelativeDelta && m_originalZoomForm != nullptr) {
						const auto& base = m_originalZoomData.cameraOffset;
						transient->zoomData.cameraOffset = {
							base.x + settings.offsetX,
							base.y + settings.offsetY,
							base.z + settings.offsetZ
						};
					} else {
						transient->zoomData.cameraOffset = { settings.offsetX, settings.offsetY, settings.offsetZ };
					}
				}
				m_lastWrittenSynthZoomData = transient->zoomData;
				instanceData->zoomData = transient;
				m_usingSynthesizedZoomForm = true;
				m_lastAppliedSettings = settings;
				m_lastSuppressOverlay = suppressVanillaOverlay;
				m_hasAppliedState = true;
			}
		} else if (instanceData->zoomData == synth) {
			instanceData->zoomData = m_originalZoomForm;
			m_usingSynthesizedZoomForm = false;
			m_lastAppliedSettings = settings;
			m_lastSuppressOverlay = suppressVanillaOverlay;
			m_hasAppliedState = true;
		} else {
			m_lastAppliedSettings = settings;
			m_lastSuppressOverlay = suppressVanillaOverlay;
			m_hasAppliedState = true;
		}
	}

	void ZoomDataController::SuspendForExternalStance(
		RE::TESObjectWEAP::InstanceData* instanceData,
		bool suppressVanillaOverlay)
	{
		std::lock_guard lock(m_mutex);

		if (!instanceData) {
			RestoreOriginalLocked();
			return;
		}
		if (!m_active || m_boundInstance != instanceData) {
			RestoreOriginalLocked();
			return;
		}

		// Keep vanilla black-screen ScopeMenu suppressed while aiming down an external 45-deg canted sight.
		if (suppressVanillaOverlay && m_hadOriginalHasScopeFlag) {
			instanceData->flags.reset(RE::WEAPON_FLAGS::kHasScope);
		}

		if (!m_suspendedForExternalStance) {
			auto* synth = reinterpret_cast<RE::BGSZoomData*>(m_syntheticZoomStorage);
			if (m_usingSynthesizedZoomForm && instanceData->zoomData == synth) {
				synth->isMod = suppressVanillaOverlay ? nullptr : m_originalIsMod;
				// If an external side-aim DLL (SideAim.dll / TullFramework.dll) has ALREADY written its 45-deg
				// canted ZoomData into our isolated transient synth, preserve it untouched.
				// Otherwise (pure-animation canted sight or delayed Papyrus ChangeZoomData), reset once to clean baseline.
				if (ZoomDataEquals(synth->zoomData, m_lastWrittenSynthZoomData)) {
					synth->zoomData = m_originalZoomData;
				}
			}
			m_suspendedForExternalStance = true;
			m_hasAppliedState = false;
		}
	}

	void ZoomDataController::RestoreScopeWheelFov() noexcept
	{
		std::lock_guard lock(m_mutex);
		if (!m_active || m_suspendedForExternalStance || !m_usingSynthesizedZoomForm) {
			return;
		}
		auto* synth = reinterpret_cast<RE::BGSZoomData*>(m_syntheticZoomStorage);
		if (m_boundInstance->zoomData == synth) {
			synth->zoomData.fovMult = m_lastWrittenSynthZoomData.fovMult;
		}
	}

	void ZoomDataController::RestoreOriginal() noexcept
	{
		std::lock_guard lock(m_mutex);
		RestoreOriginalLocked();
	}

	bool ZoomDataController::ReadCurrentLiveZoom(
		RE::TESObjectWEAP::InstanceData* instanceData,
		Foundation::ZoomDataSettings& outValues) const noexcept
	{
		std::lock_guard lock(m_mutex);
		if (m_active && m_boundInstance == instanceData) {
			if (!m_originalZoomForm) {
				return false;
			}
			outValues.fovMult = m_originalZoomData.fovMult > 0.0f ? m_originalZoomData.fovMult : 1.0f;
			outValues.offsetX = m_originalZoomData.cameraOffset.x;
			outValues.offsetY = m_originalZoomData.cameraOffset.y;
			outValues.offsetZ = m_originalZoomData.cameraOffset.z;
			return true;
		}
		if (!instanceData || !instanceData->zoomData) {
			return false;
		}
		const auto& zd = instanceData->zoomData->zoomData;
		outValues.fovMult = zd.fovMult > 0.0f ? zd.fovMult : 1.0f;
		outValues.offsetX = zd.cameraOffset.x;
		outValues.offsetY = zd.cameraOffset.y;
		outValues.offsetZ = zd.cameraOffset.z;
		return true;
	}
}
