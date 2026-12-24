#include "gameplay/WeaponStateTracker.h"
#include "foundation/StringUtils.h"
#include "compat/EngineCompat.h"
#include "foundation/ScopeCoexistenceAbi.h"
#include "foundation/ScopePoseMath.h"
#include "gameplay/ScopedMeshModifier.h"
#include "gameplay/ScopeRepository.h"
#include "gameplay/ScopeStanceMachine.h"
#include "gameplay/ZoomDataController.h"
#include "rendering/ScopeRenderer.h"
#include "ui/ImGuiManager.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace FTS::Gameplay
{
	namespace
	{
		// VTable hook wrapper for PlayerCharacter's BSTEventSink<BSAnimationGraphEvent> & PlayerCamera's BSInputEventReceiver
		class AnimGraphSinkHook : public RE::BSTEventSink<RE::BSAnimationGraphEvent>
		{
		public:
			using FnProcess = RE::BSEventNotifyControl (AnimGraphSinkHook::*)(
				const RE::BSAnimationGraphEvent&,
				RE::BSTEventSource<RE::BSAnimationGraphEvent>*);

			RE::BSEventNotifyControl HookedProcess(
				const RE::BSAnimationGraphEvent& evn,
				RE::BSTEventSource<RE::BSAnimationGraphEvent>* src)
			{
				WeaponStateTracker::Get().OnPlayerAnimationGraphEvent(evn);
				return s_original ? (this->*s_original)(evn, src) : RE::BSEventNotifyControl::kContinue;
			}

			static void Install(RE::PlayerCharacter* player)
			{
				if (s_installed || !player) {
					return;
				}
				auto* sink = Compat::AsAnimGraphSink(player);
				if (!sink) {
					return;
				}
				const auto vtableAddr = *reinterpret_cast<std::uintptr_t*>(sink);
				s_original = Compat::PatchVTableSlot(vtableAddr, 1, &AnimGraphSinkHook::HookedProcess);
				s_installed = (s_original != nullptr);
			}

		private:
			static inline FnProcess s_original{ nullptr };
			static inline bool s_installed{ false };
		};

		class CameraInputHook : public RE::BSInputEventReceiver
		{
		public:
			using FnPerformInput = void (CameraInputHook::*)(const RE::InputEvent*);

			void HookedPerformInput(const RE::InputEvent* queueHead)
			{
				bool scopeWheel = false;
				auto* ui = RE::UI::GetSingleton();
				if (queueHead && (!ui || !ui->GetMenuOpen("Console"sv))) {
					const int guiKey = ScopeRepository::Get().GetGuiKey();
					if (guiKey > 0) {
						for (const auto* ev = queueHead; ev; ev = ev->next) {
							if (ev->eventType != RE::INPUT_EVENT_TYPE::kButton) {
								continue;
							}
							const auto* btn = static_cast<const RE::ButtonEvent*>(ev);
							if (btn->device == RE::INPUT_DEVICE::kKeyboard &&
								btn->QJustPressed() &&
								static_cast<int>(btn->idCode) == guiKey) {
								UI::ImGuiManager::Get().ToggleMenuFromHotkey();
								break;
							}
						}
					}
				}
				if (ui && !ui->menuMode && !ui->GetMenuOpen("LooksMenu"sv) &&
					!UI::ImGuiManager::Get().IsMenuOpen() && queueHead) {
					scopeWheel = ScopeStanceMachine::Get().ProcessInputQueue(queueHead);
				}
				if (s_original) {
					if (scopeWheel && queueHead) {
						struct SpliceEntry
						{
							RE::InputEvent* prev{ nullptr };
							RE::InputEvent* origNext{ nullptr };
						};
						struct WheelSpliceGuard
						{
							std::array<SpliceEntry, 16> entries{};
							std::size_t count{ 0 };

							~WheelSpliceGuard() noexcept
							{
								for (std::size_t i = count; i > 0; --i) {
									entries[i - 1].prev->next = entries[i - 1].origNext;
								}
							}
						} spliceGuard;

						auto isMouseWheelEvent = [](const RE::InputEvent* ev) noexcept -> bool {
							if (!ev || ev->eventType != RE::INPUT_EVENT_TYPE::kButton) {
								return false;
							}
							const auto* btn = static_cast<const RE::ButtonEvent*>(ev);
							if (btn->device != RE::INPUT_DEVICE::kMouse) {
								return false;
							}
							const auto code = btn->GetBSButtonCode();
							return code == RE::BS_BUTTON_CODE::kWheelUp || code == RE::BS_BUTTON_CODE::kWheelDown;
						};

						auto* cur = const_cast<RE::InputEvent*>(queueHead);
						RE::InputEvent* filteredHead = nullptr;
						RE::InputEvent* prevKept = nullptr;
						while (cur) {
							RE::InputEvent* next = cur->next;
							if (isMouseWheelEvent(cur)) {
								if (prevKept && spliceGuard.count < spliceGuard.entries.size()) {
									spliceGuard.entries[spliceGuard.count++] = { prevKept, prevKept->next };
									prevKept->next = next;
								}
							} else {
								if (!filteredHead) {
									filteredHead = cur;
								}
								prevKept = cur;
							}
							cur = next;
						}

						if (filteredHead) {
							(this->*s_original)(filteredHead);
						}
					} else {
						(this->*s_original)(queueHead);
					}
				}
				// SideAim also processes the wheel through PlayerCamera. Restore only
				// the owned transient FOV after the input chain, before camera update.
				if (scopeWheel && ::GetModuleHandleW(L"SideAim.dll")) {
					ZoomDataController::Get().RestoreScopeWheelFov();
				}
			}

			static void Install(RE::PlayerCamera* cam)
			{
				if (s_installed || !cam) {
					return;
				}
				auto* receiver = Compat::AsInputEventReceiver(cam);
				if (!receiver) {
					return;
				}
				const auto vtableAddr = *reinterpret_cast<std::uintptr_t*>(receiver);
				s_original = Compat::PatchVTableSlot(vtableAddr, 0, &CameraInputHook::HookedPerformInput);
				s_installed = (s_original != nullptr);
			}

		private:
			static inline FnPerformInput s_original{ nullptr };
			static inline bool s_installed{ false };
		};

		bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) noexcept
		{
			return Foundation::ContainsIgnoreCase(haystack, needle);
		}

		bool IsNonOpticAccessoryOrAmmoPath(std::string_view path) noexcept
		{
			return ContainsCaseInsensitive(path, "P-Mag") ||
			       ContainsCaseInsensitive(path, "Magazine") ||
			       ContainsCaseInsensitive(path, "Bullet") ||
			       ContainsCaseInsensitive(path, "Casing") ||
			       ContainsCaseInsensitive(path, "Shell") ||
			       ContainsCaseInsensitive(path, "P-Laser") ||
			       ContainsCaseInsensitive(path, "LaserSight") ||
			       ContainsCaseInsensitive(path, "LaserBeam") ||
			       ContainsCaseInsensitive(path, "LaserDot") ||
			       ContainsCaseInsensitive(path, "Flashlight");
		}

		bool IsPrimaryScopeAttachmentSubtree(std::string_view path) noexcept
		{
			if (IsNonOpticAccessoryOrAmmoPath(path)) {
				return false;
			}
			return ContainsCaseInsensitive(path, "P-Scope") ||
			       ContainsCaseInsensitive(path, "P-Optic") ||
			       ContainsCaseInsensitive(path, "ScopeNormal") ||
			       ContainsCaseInsensitive(path, "ScopeAiming");
		}

		bool IsOpticOrSightMeshPath(std::string_view path) noexcept
		{
			if (IsNonOpticAccessoryOrAmmoPath(path)) {
				return false;
			}
			return ContainsCaseInsensitive(path, "P-Scope") ||
			       ContainsCaseInsensitive(path, "P-Optic") ||
			       ContainsCaseInsensitive(path, "Scope") ||
			       ContainsCaseInsensitive(path, "Sight") ||
			       ContainsCaseInsensitive(path, "Optic") ||
			       ContainsCaseInsensitive(path, "Reflex") ||
			       ContainsCaseInsensitive(path, "Lens") ||
			       ContainsCaseInsensitive(path, "Glass") ||
			       ContainsCaseInsensitive(path, "Reticle") ||
			       ContainsCaseInsensitive(path, "Holo") ||
			       ContainsCaseInsensitive(path, "ACOG") ||
			       ContainsCaseInsensitive(path, "RedDot");
		}

		bool IsCoreGunBodyMeshPath(std::string_view path, std::string_view leafName) noexcept
		{
			// Exclude core gun receiver/bolt/barrel/trigger/stock/grip/mag/laser meshes from being auto-flagged as sight lenses
			// unless they live explicitly inside a P-Scope / P-Optic attachment subtree.
			if (IsNonOpticAccessoryOrAmmoPath(path)) {
				return true;
			}
			if (IsPrimaryScopeAttachmentSubtree(path)) {
				return false;
			}
			if (ContainsCaseInsensitive(path, "WeaponBolt") ||
				ContainsCaseInsensitive(path, "WeaponTrigger") ||
				ContainsCaseInsensitive(path, "P-Barrel") ||
				ContainsCaseInsensitive(path, "P-Grip") ||
				ContainsCaseInsensitive(path, "P-Stock") ||
				ContainsCaseInsensitive(path, "P-Mag")) {
				return true;
			}
			return !IsOpticOrSightMeshPath(leafName) &&
			       (ContainsCaseInsensitive(leafName, "Receiver") ||
			        ContainsCaseInsensitive(leafName, "Bolt") ||
			        ContainsCaseInsensitive(leafName, "FiringPin") ||
			        ContainsCaseInsensitive(leafName, "Barrel") ||
			        ContainsCaseInsensitive(leafName, "Trigger") ||
			        ContainsCaseInsensitive(leafName, "Action") ||
			        ContainsCaseInsensitive(leafName, "Hammer") ||
			        ContainsCaseInsensitive(leafName, "Screws") ||
			        ContainsCaseInsensitive(leafName, "Stock") ||
			        ContainsCaseInsensitive(leafName, "Grip"));
		}

		bool LooksLikeOpticMod(std::string_view editorId, std::string_view fullName) noexcept
		{
			return ContainsCaseInsensitive(editorId, "scope") ||
			       ContainsCaseInsensitive(editorId, "sight") ||
			       ContainsCaseInsensitive(editorId, "optic") ||
			       ContainsCaseInsensitive(editorId, "reflex") ||
			       ContainsCaseInsensitive(editorId, "holo") ||
			       ContainsCaseInsensitive(editorId, "acog") ||
			       ContainsCaseInsensitive(fullName, "scope") ||
			       ContainsCaseInsensitive(fullName, "sight") ||
			       ContainsCaseInsensitive(fullName, "瞄");
		}

		bool IsIgnoredSkeletonBranch(std::string_view name) noexcept
		{
			return ContainsCaseInsensitive(name, "Pipboy") ||
			       ContainsCaseInsensitive(name, "LArm") ||
			       ContainsCaseInsensitive(name, "RArm") ||
			       ContainsCaseInsensitive(name, "Hand") ||
			       ContainsCaseInsensitive(name, "Finger") ||
			       ContainsCaseInsensitive(name, "Magazine") ||
			       ContainsCaseInsensitive(name, "Casing") ||
			       ContainsCaseInsensitive(name, "Muzzle") ||
			       ContainsCaseInsensitive(name, "TTSNode") ||
			       ContainsCaseInsensitive(name, "TTSEffectShape");
		}
	}

	WeaponStateTracker& WeaponStateTracker::Get() noexcept
	{
		static WeaponStateTracker instance;
		return instance;
	}

	void WeaponStateTracker::InitializeEventSinks()
	{
		if (!m_sinksRegistered) {
			if (auto* equipSrc = RE::TESEquipEvent::GetEventSource()) {
				equipSrc->RegisterSink(this);
			}
			if (auto* ui = RE::UI::GetSingleton()) {
				ui->GetEventSource<RE::MenuOpenCloseEvent>()->RegisterSink(this);
			}
			m_sinksRegistered = true;
		}

		AnimGraphSinkHook::Install(RE::PlayerCharacter::GetSingleton());
		CameraInputHook::Install(RE::PlayerCamera::GetSingleton());
		MarkDirty();
	}

	void WeaponStateTracker::ResetForGameLoad() noexcept
	{
		ScopedMeshModifier::Get().BindWeaponTree(nullptr, {}, false);
		std::lock_guard lock(m_mutex);
		m_ctx = {};
		m_lastFirstPerson3DPtr = 0;
		m_lastWeaponNodePtr = 0;
		m_lastInstancePtr = 0;
		m_boltCycling.store(false, std::memory_order_relaxed);
		m_animGraphSighted.store(false, std::memory_order_relaxed);
		m_boltAwaitEject.store(false, std::memory_order_relaxed);
		m_boltStartTick.store(0, std::memory_order_relaxed);
		m_dirty.store(true, std::memory_order_release);
		{
			std::lock_guard meshLock(m_meshCacheMutex);
			m_cachedCandidateMeshes.clear();
		}
		m_meshCacheGen.fetch_add(1, std::memory_order_release);
		m_meshRefreshRequested.store(false, std::memory_order_relaxed);
	}

	RE::BSEventNotifyControl WeaponStateTracker::ProcessEvent(
		const RE::TESEquipEvent& event,
		RE::BSTEventSource<RE::TESEquipEvent>*)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (player && event.actor.get() == player) {
			MarkDirty();
		}
		return RE::BSEventNotifyControl::kContinue;
	}

	RE::BSEventNotifyControl WeaponStateTracker::ProcessEvent(
		const RE::MenuOpenCloseEvent& event,
		RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
	{
		// Re-evaluate weapon OMODs & 3D when closing Weapons Workbench (ExamineMenu), Pip-Boy, or Power Armor transitions
		if (!event.opening) {
			if (event.menuName == "ExamineMenu"sv ||
				event.menuName == "PipboyMenu"sv ||
				event.menuName == "ContainerMenu"sv ||
				event.menuName == "LoadingMenu"sv) {
				MarkDirty();
			}
		}
		return RE::BSEventNotifyControl::kContinue;
	}

	void WeaponStateTracker::OnPlayerAnimationGraphEvent(const RE::BSAnimationGraphEvent& event)
	{
		const std::string_view tag(event.tag.c_str(), event.tag.size());
		if (tag == "weaponDraw"sv || tag == "weaponAttach"sv || tag == "reloadComplete"sv || tag == "GraphDeleting"sv) {
			if (tag == "weaponDraw"sv || tag == "GraphDeleting"sv) {
				m_animGraphSighted.store(false, std::memory_order_relaxed);
			}
			MarkDirty();
		}

		if (tag == "sightedStateEnter"sv) {
			m_animGraphSighted.store(true, std::memory_order_relaxed);
		} else if (tag == "sightedStateExit"sv) {
			m_animGraphSighted.store(false, std::memory_order_relaxed);
		}

		// A shot or bolt can interrupt the image even on optics that stay in ADS.
		if (tag == "WeaponFire"sv || tag == "initiateBoltStart"sv) {
			Rendering::ScopeRenderer::Get().InvalidateTemporalHistory();
		}

		// Bolt-action pause state tracking (when optics.disableDuringBolt is enabled)
		if (tag == "UpdateSighted"sv || tag == "initiateBoltStart"sv) {
			m_boltCycling.store(true, std::memory_order_relaxed);
			m_boltAwaitEject.store(true, std::memory_order_relaxed);
			m_boltStartTick.store(::GetTickCount64(), std::memory_order_relaxed);
		} else if (m_boltAwaitEject.load(std::memory_order_relaxed) &&
			(tag == "initiateStart"sv || tag == "EjectShellCasing"sv || tag == "sightedStateEnter"sv || tag == "BoltComplete"sv)) {
			ClearBoltCycling();
		}
	}

	bool WeaponStateTracker::IsBoltCycling() const noexcept
	{
		if (!m_boltCycling.load(std::memory_order_relaxed)) {
			return false;
		}
		const std::uint64_t startTick = m_boltStartTick.load(std::memory_order_relaxed);
		if (startTick != 0 && (::GetTickCount64() - startTick) > 2500u) {
			ClearBoltCycling();
			return false;
		}
		return true;
	}

	const EquippedWeaponContext& WeaponStateTracker::RefreshOnMainThread()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || !player->currentProcess || !player->currentProcess->middleHigh) {
			std::lock_guard lock(m_mutex);
			m_ctx = {};
			MarkDirty();
			return m_ctx;
		}

		// Equip and graph events invalidate immediately. Probe periodically for silent in-place swaps.
		auto* fp3D = player->Get3D(true);
		const bool dirty = m_dirty.exchange(false, std::memory_order_acq_rel);
		const auto now = std::chrono::steady_clock::now();
		auto* ancestor = static_cast<RE::NiAVObject*>(m_ctx.weaponNode.get());
		while (ancestor && ancestor != fp3D) ancestor = ancestor->parent;
		const bool probe = dirty || now >= m_nextEquipmentProbe ||
			fp3D != m_ctx.firstPersonRoot.get() || (m_ctx.weaponNode && ancestor != fp3D);
		auto* currentWeaponObj = probe && fp3D ? fp3D->GetObjectByName("Weapon"sv) : m_ctx.weaponNode.get();
		auto* currentWeaponNode = currentWeaponObj ? currentWeaponObj->IsNode() : nullptr;

		auto* liveInstance = m_ctx.instanceData;
		if (probe) {
			m_nextEquipmentProbe = now + std::chrono::milliseconds(100);
			liveInstance = nullptr;
			RE::BSAutoLock equipLock(player->currentProcess->middleHigh->equippedItemsLock);
			const auto& eq = player->currentProcess->middleHigh->equippedItems;
			for (const auto& entry : eq) {
				if (entry.item.object && entry.item.object->As<RE::TESObjectWEAP>() && entry.item.instanceData) {
					auto* candInst = static_cast<RE::TESObjectWEAP::InstanceData*>(entry.item.instanceData.get());
					if (candInst && candInst->type == RE::WEAPON_TYPE::kGun) {
						liveInstance = candInst;
						break;
					}
				}
			}
		}

		const auto fpPtr = reinterpret_cast<std::uintptr_t>(fp3D);
		const auto weapNodePtr = reinterpret_cast<std::uintptr_t>(currentWeaponNode);
		const auto instPtr = reinterpret_cast<std::uintptr_t>(liveInstance);

		const bool generationChanged =
			(fpPtr != m_lastFirstPerson3DPtr) ||
			(weapNodePtr != m_lastWeaponNodePtr) ||
			(instPtr != m_lastInstancePtr);

		if (!dirty && !generationChanged) {
			if (m_meshRefreshRequested.exchange(false, std::memory_order_acq_rel)) {
				auto meshes = EnumerateCandidateWeaponMeshes();
				{
					std::lock_guard meshLock(m_meshCacheMutex);
					m_cachedCandidateMeshes = std::move(meshes);
				}
				m_meshCacheGen.fetch_add(1, std::memory_order_release);
			}
			return m_ctx;
		}

		bool refreshMeshesAfterLock = m_meshRefreshRequested.exchange(false, std::memory_order_acq_rel) || generationChanged;
		{
			std::lock_guard lock(m_mutex);
			m_lastFirstPerson3DPtr = fpPtr;
			m_lastWeaponNodePtr = weapNodePtr;
			m_lastInstancePtr = instPtr;

			auto previous = std::move(m_ctx);
			ResolveEquippedWeaponAndConfig(player);
			ResolveFirstPersonNodes(player);

			// Bind mesh rules to ScopedMeshModifier whenever weapon 3D or active config changes
			const bool switched = previous.weapon != m_ctx.weapon || previous.instanceData != m_ctx.instanceData ||
				previous.attachedModIds != m_ctx.attachedModIds;
			auto& stance = ScopeStanceMachine::Get();
			if (switched) {
				++m_equipmentGeneration;
				stance.SetAuthoringDraft(std::nullopt);
				stance.SetEditorPreviewChannelOverride(-1);
				stance.SetPendingEditorHoverPath({});
				stance.SetPendingEditorHoverIsland({}, -1);
			}
			m_ctx.generation = m_equipmentGeneration;
			const auto activeCfg = stance.GetEffectiveConfig(m_ctx);
			stance.OnWeaponOrConfigChanged(activeCfg.get(), switched);
			if (m_ctx.hasGun && m_ctx.weaponNode && activeCfg) {
				const std::size_t chIdx = std::min(
					ScopeStanceMachine::Get().GetActiveChannelIndex(),
					activeCfg->GetChannelCount() - 1u);
				const auto activeCh = activeCfg->GetChannel(chIdx);
				const bool allowLegacyFTSNodeAutoBind =
					(chIdx == 0) && !activeCfg->legacyKeywordEditorID.empty() && !activeCh.optics.legacy2DMode;
				ScopedMeshModifier::Get().BindWeaponTree(
					m_ctx.weaponNode.get(),
					activeCh.meshRules,
					allowLegacyFTSNodeAutoBind);
			} else {
				ScopedMeshModifier::Get().BindWeaponTree(nullptr, {}, false);
			}

		}

		if (refreshMeshesAfterLock) {
			auto meshes = EnumerateCandidateWeaponMeshes();
			{
				std::lock_guard meshLock(m_meshCacheMutex);
				m_cachedCandidateMeshes = std::move(meshes);
			}
			m_meshCacheGen.fetch_add(1, std::memory_order_release);
		}
		return m_ctx;
	}

	std::vector<CandidateMeshEntry> WeaponStateTracker::GetCachedCandidateMeshes(std::uint64_t* outGeneration) const
	{
		std::lock_guard meshLock(m_meshCacheMutex);
		if (outGeneration) {
			*outGeneration = m_meshCacheGen.load(std::memory_order_acquire);
		}
		return m_cachedCandidateMeshes;
	}

	WeaponPreviewSpaceSnapshot WeaponStateTracker::GetCachedPreviewSpaceSnapshot() const
	{
		std::lock_guard meshLock(m_meshCacheMutex);
		return m_cachedPreviewSpace;
	}

	EquippedWeaponContext WeaponStateTracker::GetSnapshot() const
	{
		std::lock_guard lock(m_mutex);
		return m_ctx;
	}

	void WeaponStateTracker::ResolveEquippedWeaponAndConfig(RE::PlayerCharacter* player)
	{
		m_ctx = {};
		if (!player || !player->currentProcess || !player->currentProcess->middleHigh) {
			return;
		}

		// Step 1: Read equipped firearm & refcounted InstanceData under equippedItemsLock (scan all slots so grenades in slot 0 don't hide the gun)
		ClearBoltCycling();
		m_animGraphSighted.store(false, std::memory_order_relaxed);
		{
			RE::BSAutoLock equipLock(player->currentProcess->middleHigh->equippedItemsLock);
			const auto& equipped = player->currentProcess->middleHigh->equippedItems;
			for (const auto& entry : equipped) {
				if (!entry.item.object || !entry.item.instanceData) {
					continue;
				}
				auto* weap = entry.item.object->As<RE::TESObjectWEAP>();
				if (!weap) {
					continue;
				}
				auto* inst = static_cast<RE::TESObjectWEAP::InstanceData*>(entry.item.instanceData.get());
				if (inst && inst->type == RE::WEAPON_TYPE::kGun) {
					m_ctx.weapon = weap;
					m_ctx.instanceData = inst;
					m_ctx.instanceOwner.reset(inst);
					break;
				}
			}
			if (!m_ctx.weapon || !m_ctx.instanceData) {
				m_ctx = {};
				return;
			}
		}

		m_ctx.hasGun = true;
		m_ctx.weaponName = m_ctx.weapon->GetFullName();
		if (m_ctx.weaponName.empty()) {
			m_ctx.weaponName = m_ctx.weapon->GetFormEditorID();
		}
		if (auto* file = m_ctx.weapon->GetFile(0)) {
			m_ctx.weaponIdentity = { m_ctx.weapon->GetLocalFormID(), file->filename };
		}

		// Step 2: Inspect equipped stack's BGSObjectInstanceExtra to extract all attached OMODs (ESP-free matching)
		if (player->inventoryList) {
			RE::BSAutoReadLock invLock(player->inventoryList->rwLock);
			for (const auto& item : player->inventoryList->data) {
				if (item.object != m_ctx.weapon) {
					continue;
				}
				for (auto stack = item.stackData; stack; stack = stack->nextStack) {
					if (!stack->IsEquipped()) {
						continue;
					}
					auto* extra = stack->extra.get();
					auto* objExtra = extra ? extra->GetByType<RE::BGSObjectInstanceExtra>() : nullptr;
					if (objExtra && objExtra->values) {
						for (const auto& entry : objExtra->GetIndexData()) {
							auto* modForm = RE::TESForm::GetFormByID(entry.objectID);
							if (!modForm || !modForm->GetFile(0)) {
								continue;
							}
							Foundation::FormIdentity id{ modForm->GetLocalFormID(), modForm->GetFile(0)->filename };
							if (!id.Valid()) {
								continue;
							}
							m_ctx.attachedModIds.push_back(id);

							AttachedModInfo modInfo{};
							modInfo.identity = std::move(id);
							modInfo.editorID = modForm->GetFormEditorID() ? modForm->GetFormEditorID() : "";
							if (const auto* fullNameForm = modForm->As<RE::TESFullName>()) {
								modInfo.fullName = fullNameForm->GetFullName();
							}
							if (modInfo.fullName.empty()) {
								modInfo.fullName = !modInfo.editorID.empty() ? modInfo.editorID : modInfo.identity.Key();
							}
							modInfo.isLikelyOptic = LooksLikeOpticMod(modInfo.editorID, modInfo.fullName);
							m_ctx.attachedMods.push_back(std::move(modInfo));
						}
					}
					break;
				}
				break;
			}
		}

		// Sort optic OMODs first for convenient 1-click authoring in ImGui.
		std::stable_sort(m_ctx.attachedMods.begin(), m_ctx.attachedMods.end(),
			[](const AttachedModInfo& a, const AttachedModInfo& b) {
				return a.isLikelyOptic > b.isLikelyOptic;
			});

		// Step 3: Match v2 ESP-free config first; if none matches, fall back to optimized v1 Legacy FTS_* keyword lookup.
		if (m_ctx.weaponIdentity.Valid()) {
			m_ctx.matchedConfig = ScopeRepository::Get().MatchEspFreeConfig(m_ctx.weaponIdentity, m_ctx.attachedModIds);
		}
		if (!m_ctx.matchedConfig) {
			m_ctx.matchedConfig = MatchLegacyKeywordConfig(player, m_ctx.instanceData);
		}

		// Step 4: Coexistence arbitration with TrueThroughScope (TTS wins by default unless FTS overrideTts is true).
		m_ctx.ttsAlsoMatched = false;
		m_ctx.yieldedToTts = false;
		m_ctx.shadowedByTtsConfig.reset();
		if (m_ctx.hasGun && m_ctx.weaponIdentity.Valid()) {
			std::vector<ScopeCoexistence::ScopeFormIdPair> modPairs;
			modPairs.reserve(m_ctx.attachedModIds.size());
			for (const auto& id : m_ctx.attachedModIds) {
				modPairs.push_back({ id.modFileName.c_str(), id.localFormID, 0u });
			}
			ScopeCoexistence::ScopeWeaponMatchQuery query{};
			query.structSize = sizeof(ScopeCoexistence::ScopeWeaponMatchQuery);
			query.abiVersion = ScopeCoexistence::kAbiVersion;
			query.weaponModName = m_ctx.weaponIdentity.modFileName.c_str();
			query.weaponLocalFormID = m_ctx.weaponIdentity.localFormID;
			query.attachedModCount = static_cast<std::uint32_t>(modPairs.size());
			query.attachedMods = modPairs.empty() ? nullptr : modPairs.data();
			if (ScopeCoexistence::DoesPeerTtsMatchWeapon(query)) {
				m_ctx.ttsAlsoMatched = true;
				const auto draft = ScopeStanceMachine::Get().GetAuthoringDraftSnapshot();
				const bool draftMatches = draft && (
					(draft->IsModernEspFree() && (
						draft->targetForm == m_ctx.weaponIdentity ||
						std::find(m_ctx.attachedModIds.begin(), m_ctx.attachedModIds.end(), draft->targetForm) != m_ctx.attachedModIds.end()) &&
						(draft->match.Empty() || draft->match.Matches(m_ctx.weaponIdentity, m_ctx.attachedModIds))) ||
					(!draft->IsModernEspFree() && m_ctx.matchedConfig && draft->ConfigKey() == m_ctx.matchedConfig->ConfigKey()));
				const bool effectiveOverride = draftMatches
					? draft->overrideTts
					: (m_ctx.matchedConfig && m_ctx.matchedConfig->overrideTts);
				if (!effectiveOverride) {
					m_ctx.yieldedToTts = true;
					m_ctx.shadowedByTtsConfig = std::move(m_ctx.matchedConfig);
					m_ctx.matchedConfig.reset();
				}
			}
		}
	}

	std::shared_ptr<const Foundation::ScopeConfig> WeaponStateTracker::MatchLegacyKeywordConfig(
		RE::PlayerCharacter* player,
		RE::TESObjectWEAP::InstanceData* instance) const
	{
		if (!player || !instance || !instance->keywords) {
			return nullptr;
		}

		RE::BSScrapArray<const RE::BGSKeyword*> weaponKws;
		instance->keywords->CollectAllKeywords(weaponKws, nullptr);

		auto& repo = ScopeRepository::Get();
		for (const auto* kw : weaponKws) {
			if (!kw || kw->formEditorID.empty()) {
				continue;
			}
			const std::string_view editorId(kw->formEditorID.c_str(), kw->formEditorID.size());
			if (!editorId.starts_with("FTS_"sv)) {
				continue;
			}

			const auto candidates = repo.FindLegacyKeywordCandidates(editorId);
			for (const auto& candidate : candidates) {
				// Check AdditionalKeywords on weapon instance
				bool allAddMatched = true;
				for (const auto& reqKw : candidate->stanceRules.additionalWeaponKeywords) {
					if (!instance->keywords->HasKeywordString(reqKw)) {
						allAddMatched = false;
						break;
					}
				}
				if (!allAddMatched) {
					continue;
				}

				// Check AnimFlavorKeywordEditorID on player (if specified)
				if (!candidate->stanceRules.requireAnimFlavorKeyword.empty()) {
					auto* flavorForm = RE::TESForm::GetFormByEditorID(candidate->stanceRules.requireAnimFlavorKeyword);
					auto* flavorKw = flavorForm ? flavorForm->As<RE::BGSKeyword>() : nullptr;
					if (!flavorKw || !player->HasKeyword(flavorKw)) {
						continue;
					}
				}
				return candidate;
			}
		}
		return nullptr;
	}

	void WeaponStateTracker::ResolveFirstPersonNodes(RE::PlayerCharacter* player)
	{
		auto* fp3D = player ? player->Get3D(true) : nullptr;
		if (!fp3D) {
			return;
		}
		m_ctx.firstPersonRoot.reset(fp3D);
		if (auto* cam = fp3D->GetObjectByName("Camera"sv)) {
			m_ctx.cameraNode.reset(cam);
		}
		if (auto* weapObj = fp3D->GetObjectByName("Weapon"sv)) {
			if (auto* weapNode = weapObj->IsNode()) {
				m_ctx.weaponNode.reset(weapNode);
			}
		}
	}

	std::vector<CandidateMeshEntry> WeaponStateTracker::EnumerateCandidateWeaponMeshes() const
	{
		std::vector<CandidateMeshEntry> results;
		RE::NiPointer<RE::NiNode> weaponRoot;
		RE::NiPointer<RE::NiAVObject> camNode;
		RE::TESObjectWEAP::InstanceData* instData = nullptr;
		{
			std::lock_guard lock(m_mutex);
			weaponRoot = m_ctx.weaponNode;
			camNode = m_ctx.cameraNode;
			instData = m_ctx.instanceData;
		}
		if (!weaponRoot) {
			return results;
		}

		Foundation::Vec3 baseCamOrigin{};
		Foundation::Vec3 rayOrigin{};
		Foundation::Vec3 rayRight{};
		Foundation::Vec3 rayDir{};
		Foundation::Vec3 rayUp{};
		Compat::GetFirstPersonCameraBasis(camNode.get(), baseCamOrigin, rayRight, rayDir, rayUp);
		rayOrigin = baseCamOrigin;
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			const bool inAds = (player->gunState == RE::GUN_STATE::kSighted || player->gunState == RE::GUN_STATE::kFireSighted);
			if (inAds && instData && instData->zoomData) {
				const auto& zOff = instData->zoomData->zoomData.cameraOffset;
				rayOrigin = rayOrigin + rayRight * zOff.x + rayDir * zOff.y + rayUp * zOff.z;
			}
		}

		const Foundation::Fo4Transform weapRootWorld = Compat::ToFo4Transform(weaponRoot->world);
		const Foundation::Fo4Mat3 orthoRootRot{ {
			Foundation::Normalize(weapRootWorld.rotate.row[0]),
			Foundation::Normalize(weapRootWorld.rotate.row[1]),
			Foundation::Normalize(weapRootWorld.rotate.row[2])
		} };

		WeaponPreviewSpaceSnapshot previewSpace{};
		previewSpace.valid = true;
		previewSpace.nodeTransforms.emplace(std::string{}, Foundation::Fo4Transform{});
		previewSpace.baseCameraOriginInWeaponSpace = Foundation::TransformWorldPointToLocalFO4(weapRootWorld, baseCamOrigin);
		previewSpace.camRightInWeaponSpace = Foundation::Normalize(Foundation::InverseTransformVectorFO4(orthoRootRot, rayRight));
		previewSpace.camFwdInWeaponSpace = Foundation::Normalize(Foundation::InverseTransformVectorFO4(orthoRootRot, rayDir));
		previewSpace.camUpInWeaponSpace = Foundation::Normalize(Foundation::InverseTransformVectorFO4(orthoRootRot, rayUp));

		auto walk = [&](auto& self, RE::NiAVObject* obj) -> void {
			if (!obj) {
				return;
			}
			const std::string_view nameView = !obj->name.empty()
				? std::string_view(obj->name.c_str(), obj->name.size())
				: std::string_view{};
			if (IsIgnoredSkeletonBranch(nameView)) {
				return;
			}

			if (auto* tri = obj->IsTriShape()) {
				CandidateMeshEntry entry{};
				entry.relativePath = ScopedMeshModifier::BuildNiPath(weaponRoot.get(), tri);
				entry.shortName = !nameView.empty() ? std::string(nameView) : "(unnamed BSTriShape)";
				entry.numTriangles = tri->numTriangles;
				entry.numVertices = tri->numVertices;

				RE::NiPoint3 worldCenterPt{};
				Compat::GetTriShapeWorldBound(tri, worldCenterPt, entry.boundRadius);

				const Foundation::Vec3 center{
					worldCenterPt.x,
					worldCenterPt.y,
					worldCenterPt.z
				};
				entry.distanceToAimRay = Foundation::DistancePointToRay(rayOrigin, rayDir, center, entry.forwardDepth);
				entry.hasAlphaOrEffect = (tri->properties[0].get() != nullptr) ||
				                         (tri->properties[1].get() != nullptr &&
				                          tri->properties[1]->GetRTTI() == REL::Relocation<const RE::NiRTTI*>{ RE::BSEffectShaderProperty::Ni_RTTI }.get());

				const bool isOpticPart = IsOpticOrSightMeshPath(entry.relativePath);
				const bool isCoreBody = IsCoreGunBodyMeshPath(entry.relativePath, entry.shortName);
				entry.isOpticSubtree = IsPrimaryScopeAttachmentSubtree(entry.relativePath) || isOpticPart;

				entry.hardwareBinding = Compat::ExtractHardwareBinding(tri);
				entry.keepAliveVB = entry.hardwareBinding.vertexBuffer;
				entry.keepAliveIB = entry.hardwareBinding.indexBuffer;
				entry.weaponSpaceTransform = Foundation::ComputeRelativeTransformFO4(
					weapRootWorld,
					Compat::ToFo4Transform(tri->world));
				entry.weaponSpaceBoundCenter = Foundation::TransformWorldPointToLocalFO4(weapRootWorld, center);
				previewSpace.nodeTransforms.emplace(entry.relativePath, entry.weaponSpaceTransform);

				entry.isLikelyCenterLens =
					!isCoreBody &&
					(isOpticPart ||
					 ((entry.forwardDepth > -2.0f) &&
					  (entry.boundRadius > 0.15f && entry.boundRadius < 12.0f) &&
					  (entry.distanceToAimRay <= std::max(entry.boundRadius * 1.35f, 2.2f))));

				if (!entry.relativePath.empty()) {
					results.push_back(std::move(entry));
				}
				return;
			}

			if (auto* node = obj->IsNode()) {
				if (node != weaponRoot.get()) {
					const std::string nodeRel = ScopedMeshModifier::BuildNiPath(weaponRoot.get(), node);
					if (!nodeRel.empty()) {
						previewSpace.nodeTransforms.emplace(
							nodeRel,
							Foundation::ComputeRelativeTransformFO4(weapRootWorld, Compat::ToFo4Transform(node->world)));
					}
				}
				for (std::uint16_t i = 0; i < node->children.capacity(); ++i) {
					self(self, node->children[i].get());
				}
			}
		};

		walk(walk, weaponRoot.get());
		{
			std::lock_guard meshLock(m_meshCacheMutex);
			m_cachedPreviewSpace = std::move(previewSpace);
		}

		// Rank primary P-Scope / P-Optic attachment meshes first (rearmost ocular lenses before front objective/body),
		// then optic/glass candidates, then center-aligned candidates, then by distance to aim ray.
		std::sort(results.begin(), results.end(), [](const CandidateMeshEntry& a, const CandidateMeshEntry& b) {
			const bool aScopeTree = IsPrimaryScopeAttachmentSubtree(a.relativePath);
			const bool bScopeTree = IsPrimaryScopeAttachmentSubtree(b.relativePath);
			if (aScopeTree != bScopeTree) {
				return aScopeTree > bScopeTree;
			}
			if (aScopeTree && bScopeTree) {
				// Inside P-Scope: rank coaxial lens-sized discs (radius <= 2.8) and rearmost ocular parts first.
				const bool aRearLens = (a.boundRadius > 0.15f && a.boundRadius <= 2.8f && a.distanceToAimRay <= 2.5f);
				const bool bRearLens = (b.boundRadius > 0.15f && b.boundRadius <= 2.8f && b.distanceToAimRay <= 2.5f);
				if (aRearLens != bRearLens) {
					return aRearLens > bRearLens;
				}
				if (aRearLens && bRearLens && std::abs(a.forwardDepth - b.forwardDepth) > 0.5f) {
					return a.forwardDepth < b.forwardDepth;
				}
			}
			const bool aOpticGlass = IsOpticOrSightMeshPath(a.relativePath) && a.hasAlphaOrEffect;
			const bool bOpticGlass = IsOpticOrSightMeshPath(b.relativePath) && b.hasAlphaOrEffect;
			if (aOpticGlass != bOpticGlass) {
				return aOpticGlass > bOpticGlass;
			}
			const bool aOptic = IsOpticOrSightMeshPath(a.relativePath);
			const bool bOptic = IsOpticOrSightMeshPath(b.relativePath);
			if (aOptic != bOptic) {
				return aOptic > bOptic;
			}
			if (a.isLikelyCenterLens != b.isLikelyCenterLens) {
				return a.isLikelyCenterLens > b.isLikelyCenterLens;
			}
			return a.distanceToAimRay < b.distanceToAimRay;
		});

		return results;
	}

	std::vector<std::string> WeaponStateTracker::FindOverlappingTransparentSiblings(std::string_view carrierRelativePath) const
	{
		std::vector<std::string> overlaps;
		RE::NiPointer<RE::NiNode> weaponRoot;
		RE::NiPointer<RE::NiAVObject> cameraNode;
		{
			std::lock_guard lock(m_mutex);
			weaponRoot = m_ctx.weaponNode;
			cameraNode = m_ctx.cameraNode;
		}
		if (!weaponRoot || carrierRelativePath.empty()) {
			return overlaps;
		}

		auto* carrierObj = ScopedMeshModifier::ResolveNiPath(weaponRoot.get(), carrierRelativePath);
		if (!carrierObj) {
			return overlaps;
		}

		// Find immediate optic view group (e.g. STS ScopeViewParts / ScopeAiming) if present, and ensure its world transforms are fresh
		RE::NiAVObject* sharedAimingSubtree = nullptr;
		for (auto* anc = carrierObj->parent; anc && anc != weaponRoot.get(); anc = anc->parent) {
			const std::string_view nm = !anc->name.empty() ? std::string_view(anc->name.c_str(), anc->name.size()) : std::string_view{};
			if (nm == "ScopeViewParts"sv || nm == "ScopeAiming"sv) {
				sharedAimingSubtree = anc;
				RE::NiUpdateData ud{};
				sharedAimingSubtree->Update(ud);
			}
		}

		RE::NiPoint3 carrierWorldPt = carrierObj->worldBound.center;
		float carrierRadius = carrierObj->worldBound.fRadius;
		if (const auto* carrierTri = carrierObj->IsTriShape()) {
			Compat::GetTriShapeWorldBound(carrierTri, carrierWorldPt, carrierRadius);
		}
		const Foundation::Vec3 carrierCenter{ carrierWorldPt.x, carrierWorldPt.y, carrierWorldPt.z };
		const float threshold = std::max(carrierRadius * 1.45f, 1.8f);

		Foundation::Vec3 camPos{}, camRight{}, camFwd{}, camUp{};
		Compat::GetFirstPersonCameraBasis(cameraNode.get(), camPos, camRight, camFwd, camUp);
		const auto sightBasis = Foundation::ResolveWeaponSightBasisFO4(
			Compat::ToFo4Mat3(carrierObj->parent ? carrierObj->parent->world.rotate : weaponRoot->world.rotate),
			camRight, camFwd, camUp);

		auto isDescendantOf = [](const RE::NiAVObject* node, const RE::NiAVObject* root) noexcept {
			if (!node || !root) return false;
			for (auto* cur = node->parent; cur; cur = cur->parent) {
				if (cur == root) return true;
			}
			return false;
		};

		auto walk = [&](auto& self, RE::NiAVObject* obj) -> void {
			if (!obj || obj == carrierObj) {
				return;
			}
			if (auto* tri = obj->IsTriShape()) {
				const bool hasAlphaOrFx = (tri->properties[0].get() != nullptr) ||
				                          (tri->properties[1].get() != nullptr &&
				                           tri->properties[1]->GetRTTI() == REL::Relocation<const RE::NiRTTI*>{ RE::BSEffectShaderProperty::Ni_RTTI }.get());
				RE::NiPoint3 triPt{};
				float triRad = 0.0f;
				Compat::GetTriShapeWorldBound(tri, triPt, triRad);
				if (hasAlphaOrFx) {
					const bool inSameAimingGroup = (sharedAimingSubtree != nullptr) && isDescendantOf(tri, sharedAimingSubtree);
					const Foundation::Vec3 delta = Foundation::Vec3{ triPt.x, triPt.y, triPt.z } - carrierCenter;
					const float axialDist = std::abs(Foundation::Dot(delta, sightBasis.forward));
					const Foundation::Vec3 radialVec = delta - sightBasis.forward * Foundation::Dot(delta, sightBasis.forward);
					const float radialDist = Foundation::Length(radialVec);
					const bool coaxialAlongTube = (triRad <= threshold * 2.2f) && (radialDist <= std::min(threshold, 2.4f)) && (axialDist <= 26.0f);

					if (inSameAimingGroup || coaxialAlongTube || (triRad <= threshold * 1.6f && Foundation::Length(delta) <= threshold)) {
						auto path = ScopedMeshModifier::BuildNiPath(weaponRoot.get(), tri);
						if (!path.empty()) {
							overlaps.push_back(std::move(path));
						}
					}
				}
				return;
			}
			if (auto* node = obj->IsNode()) {
				for (std::uint16_t i = 0; i < node->children.capacity(); ++i) {
					self(self, node->children[i].get());
				}
			}
		};

		walk(walk, weaponRoot.get());
		return overlaps;
	}
}
