#include "gameplay/ScopeStanceMachine.h"
#include "compat/EngineCompat.h"
#include "foundation/FovProjectionMath.h"
#include "foundation/ScopePoseMath.h"
#include "gameplay/ScopedMeshModifier.h"
#include "gameplay/ScopeRepository.h"
#include "gameplay/ThermalActorTracker.h"
#include "gameplay/WeaponStateTracker.h"
#include "gameplay/ZoomDataController.h"
#include "rendering/HookManager.h"
#include "rendering/ScopeRenderer.h"
#include "ui/ImGuiManager.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace FTS::Gameplay
{
	ScopeStanceMachine& ScopeStanceMachine::Get() noexcept
	{
		static ScopeStanceMachine instance;
		return instance;
	}

	void ScopeStanceMachine::SetInGame(bool inGame) noexcept
	{
		m_inGame.store(inGame, std::memory_order_release);
		if (!inGame) {
			m_zoomInputOwnsWheel.store(false, std::memory_order_relaxed);
			m_pendingWheelMilliNotches.store(0, std::memory_order_relaxed);
			m_zoomThrowLever.Reset();
			m_adsTransition.Reset();
			m_nucController.Reset();
			m_visionMode.store(static_cast<std::uint8_t>(ActiveVisionMode::kNone), std::memory_order_relaxed);
			m_comboModifierHeld.store(false, std::memory_order_relaxed);
			m_comboThermalPaletteModifierHeld.store(false, std::memory_order_relaxed);
			m_thermalPaletteOffset.store(0, std::memory_order_relaxed);
			m_thermalExplicitPaletteOverride.store(-1, std::memory_order_relaxed);
			m_cameraOffsetBlend = 0.0f;
			m_lastAdsFovAdjustTarget = 0.0f;
			ScopedMeshModifier::Get().RestoreBaselineState();
			ZoomDataController::Get().RestoreOriginal();
			ThermalActorTracker::Get().Reset();
			Rendering::ScopeRenderer::Get().ClearFramePacket();
			Rendering::ScopeRenderer::Get().ClearSubmeshFilters();
			Rendering::ScopeRenderer::Get().ClearThermalSnapshot();
		}
	}

	void ScopeStanceMachine::AdjustZoomByWheel(float wheelSteps) noexcept
	{
		if (!std::isfinite(wheelSteps) || std::abs(wheelSteps) < 1e-4f) {
			return;
		}
		const int deltaMilli = static_cast<int>(std::lround(std::clamp(wheelSteps, -64.0f, 64.0f) * 1000.0f));
		if (deltaMilli != 0) {
			m_pendingWheelMilliNotches.fetch_add(deltaMilli, std::memory_order_relaxed);
		}
	}

	void ScopeStanceMachine::SetTargetMagnification(float requestedZoom) noexcept
	{
		if (!std::isfinite(requestedZoom)) {
			return;
		}
		const float clamped = std::clamp(requestedZoom, 0.25f, 32.0f);
		m_pendingWheelMilliNotches.store(0, std::memory_order_relaxed);
		m_targetZoom.store(clamped, std::memory_order_relaxed);
		m_currentZoom.store(clamped, std::memory_order_relaxed);
		const std::size_t idx = m_activeChannelIndexAtomic.load(std::memory_order_relaxed);
		if (idx < Foundation::ScopeConfig::kMaxChannels) {
			m_channelZoomMemory[idx] = clamped;
			m_channelZoomInitialized[idx] = true;
		}
		m_zoomThrowLever.SnapToMagnification(clamped, 0.25f, 32.0f);
	}

	void ScopeStanceMachine::SetNightVisionActive(bool enabled) noexcept
	{
		if (enabled) {
			m_visionMode.store(static_cast<std::uint8_t>(ActiveVisionMode::kNightVision), std::memory_order_relaxed);
		} else if (m_visionMode.load(std::memory_order_relaxed) == static_cast<std::uint8_t>(ActiveVisionMode::kNightVision)) {
			m_visionMode.store(static_cast<std::uint8_t>(ActiveVisionMode::kNone), std::memory_order_relaxed);
		}
	}

	void ScopeStanceMachine::SetThermalVisionActive(bool enabled, int paletteOverride) noexcept
	{
		if (paletteOverride >= 0 && paletteOverride < Foundation::OpticsSettings::kThermalPaletteCount) {
			m_thermalExplicitPaletteOverride.store(paletteOverride, std::memory_order_relaxed);
		} else if (!enabled) {
			m_thermalExplicitPaletteOverride.store(-1, std::memory_order_relaxed);
		}
		if (enabled) {
			const auto prev = m_visionMode.exchange(
				static_cast<std::uint8_t>(ActiveVisionMode::kThermal),
				std::memory_order_relaxed);
			if (prev != static_cast<std::uint8_t>(ActiveVisionMode::kThermal) &&
				m_activeChannelThermalNuc.load(std::memory_order_relaxed)) {
				m_pendingNucTrigger.store(true, std::memory_order_relaxed);
			}
		} else if (m_visionMode.load(std::memory_order_relaxed) == static_cast<std::uint8_t>(ActiveVisionMode::kThermal)) {
			m_visionMode.store(static_cast<std::uint8_t>(ActiveVisionMode::kNone), std::memory_order_relaxed);
		}
	}

	void ScopeStanceMachine::CycleThermalPalette() noexcept
	{
		m_thermalExplicitPaletteOverride.store(-1, std::memory_order_relaxed);
		const int prev = m_thermalPaletteOffset.load(std::memory_order_relaxed);
		m_thermalPaletteOffset.store((prev + 1) % Foundation::OpticsSettings::kThermalPaletteCount, std::memory_order_relaxed);
		if (m_activeChannelThermalNuc.load(std::memory_order_relaxed)) {
			m_pendingNucTrigger.store(true, std::memory_order_relaxed);
		}
	}

	bool ScopeStanceMachine::ProcessInputQueue(const RE::InputEvent* queueHead) noexcept
	{
		if (UI::ImGuiManager::Get().IsMenuOpen()) {
			m_comboModifierHeld.store(false, std::memory_order_relaxed);
			m_comboThermalPaletteModifierHeld.store(false, std::memory_order_relaxed);
			return false;
		}
		bool scopeWheel = false;
		const auto& repo = ScopeRepository::Get();
		const int guiKey = repo.GetGuiKey();
		const int nvKey = repo.GetNvKey();
		const int comboNVKey = repo.GetComboNvKey();
		const int thermalPalKey = repo.GetThermalPaletteKey();
		const int comboThermalPalKey = repo.GetComboThermalPaletteKey();
		const bool wheelOwned = OwnsZoomWheelInput();

		auto matchesModifierVk = [](int configuredVk, int eventVk) noexcept -> bool {
			if (configuredVk <= 0 || eventVk <= 0) return false;
			if (configuredVk == eventVk) return true;
			if (configuredVk == VK_SHIFT || configuredVk == VK_LSHIFT || configuredVk == VK_RSHIFT) {
				return eventVk == VK_SHIFT || eventVk == VK_LSHIFT || eventVk == VK_RSHIFT;
			}
			if (configuredVk == VK_CONTROL || configuredVk == VK_LCONTROL || configuredVk == VK_RCONTROL) {
				return eventVk == VK_CONTROL || eventVk == VK_LCONTROL || eventVk == VK_RCONTROL;
			}
			if (configuredVk == VK_MENU || configuredVk == VK_LMENU || configuredVk == VK_RMENU) {
				return eventVk == VK_MENU || eventVk == VK_LMENU || eventVk == VK_RMENU;
			}
			return false;
		};
		auto isModifierDownAsync = [](int configuredVk) noexcept -> bool {
			if (configuredVk <= 0) return false;
			if ((::GetAsyncKeyState(configuredVk) & 0x8000) != 0) return true;
			if (configuredVk == VK_LSHIFT || configuredVk == VK_RSHIFT) {
				return (::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
			}
			if (configuredVk == VK_LCONTROL || configuredVk == VK_RCONTROL) {
				return (::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
			}
			if (configuredVk == VK_LMENU || configuredVk == VK_RMENU) {
				return (::GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
			}
			return false;
		};

		auto toggleChannelVisionMode = [&]() noexcept {
			const auto diag = GetDiagnostics();
			if (!diag.hasConfig || !diag.isInADS) {
				return;
			}
			const bool nvCap = m_activeChannelNvCapable.load(std::memory_order_relaxed);
			const bool thCap = m_activeChannelThermalCapable.load(std::memory_order_relaxed);
			if (!nvCap && !thCap) {
				return;
			}
			const auto cur = static_cast<ActiveVisionMode>(m_visionMode.load(std::memory_order_relaxed));
			ActiveVisionMode next = ActiveVisionMode::kNone;
			if (nvCap && thCap) {
				if (cur == ActiveVisionMode::kNone) next = ActiveVisionMode::kNightVision;
				else if (cur == ActiveVisionMode::kNightVision) next = ActiveVisionMode::kThermal;
				else next = ActiveVisionMode::kNone;
			} else if (thCap) {
				next = (cur == ActiveVisionMode::kThermal) ? ActiveVisionMode::kNone : ActiveVisionMode::kThermal;
			} else {
				next = (cur == ActiveVisionMode::kNightVision) ? ActiveVisionMode::kNone : ActiveVisionMode::kNightVision;
			}
			m_visionMode.store(static_cast<std::uint8_t>(next), std::memory_order_relaxed);
			if (next == ActiveVisionMode::kThermal && m_activeChannelThermalNuc.load(std::memory_order_relaxed)) {
				m_pendingNucTrigger.store(true, std::memory_order_relaxed);
			}
		};

		bool nvModSeenInQueue = false;
		bool thermalModSeenInQueue = false;
		for (const auto* ev = queueHead; ev; ev = ev->next) {
			if (ev->eventType != RE::INPUT_EVENT_TYPE::kButton) {
				continue;
			}
			const auto* btn = static_cast<const RE::ButtonEvent*>(ev);
			if (btn->device != RE::INPUT_DEVICE::kKeyboard) {
				continue;
			}
			const int vk = static_cast<int>(btn->idCode);
			if (comboNVKey > 0 && matchesModifierVk(comboNVKey, vk)) {
				m_comboModifierHeld.store(btn->value > 0.0f, std::memory_order_relaxed);
				nvModSeenInQueue = true;
			}
			if (comboThermalPalKey > 0 && matchesModifierVk(comboThermalPalKey, vk)) {
				m_comboThermalPaletteModifierHeld.store(btn->value > 0.0f, std::memory_order_relaxed);
				thermalModSeenInQueue = true;
			}
		}

		for (const auto* ev = queueHead; ev; ev = ev->next) {
			if (ev->eventType != RE::INPUT_EVENT_TYPE::kButton) {
				continue;
			}
			const auto* btn = static_cast<const RE::ButtonEvent*>(ev);
			if (btn->device == RE::INPUT_DEVICE::kMouse) {
				const auto code = btn->GetBSButtonCode();
				if (code == RE::BS_BUTTON_CODE::kWheelUp || code == RE::BS_BUTTON_CODE::kWheelDown) {
					if (wheelOwned) {
						scopeWheel = true;
					}
				}
			}
			if (btn->device != RE::INPUT_DEVICE::kKeyboard) {
				continue;
			}

			const int vk = static_cast<int>(btn->idCode);
			if (wheelOwned && btn->QJustPressed() && (vk == VK_ADD || vk == VK_SUBTRACT)) {
				const bool bound = (vk == guiKey) || (nvKey > 0 && vk == nvKey) || (comboNVKey > 0 && matchesModifierVk(comboNVKey, vk)) ||
				                   (thermalPalKey > 0 && vk == thermalPalKey) || (comboThermalPalKey > 0 && matchesModifierVk(comboThermalPalKey, vk));
				if (!bound) {
					AdjustZoomByWheel(vk == VK_ADD ? 1.0f : -1.0f);
				}
			}
			if (nvKey > 0 && vk == nvKey && btn->QJustPressed()) {
				const bool modHeld = (comboNVKey <= 0) ||
					(nvModSeenInQueue
						? m_comboModifierHeld.load(std::memory_order_relaxed)
						: (m_comboModifierHeld.load(std::memory_order_relaxed) || isModifierDownAsync(comboNVKey)));
				if (modHeld) {
					toggleChannelVisionMode();
				}
			}
			if (thermalPalKey > 0 && vk == thermalPalKey && btn->QJustPressed()) {
				const bool modHeld = (comboThermalPalKey <= 0) ||
					(thermalModSeenInQueue
						? m_comboThermalPaletteModifierHeld.load(std::memory_order_relaxed)
						: (m_comboThermalPaletteModifierHeld.load(std::memory_order_relaxed) || isModifierDownAsync(comboThermalPalKey)));
				if (modHeld) {
					const auto diag = GetDiagnostics();
					if (diag.hasConfig && diag.isInADS && IsThermalVisionActive() &&
						m_activeChannelThermalCapable.load(std::memory_order_relaxed)) {
						CycleThermalPalette();
					}
				}
			}
		}
		return scopeWheel;
	}

	void ScopeStanceMachine::OnWeaponOrConfigChanged(const Foundation::ScopeConfig* config, bool switched) noexcept
	{
		m_cachedChannelConfigPtr = nullptr;
		if (switched || !config) m_submeshRequests.clear();
		if (switched) {
			m_lastBoundConfigKey.clear();
			m_hasAppliedZoomSettings = false;
			m_visionMode.store(static_cast<std::uint8_t>(ActiveVisionMode::kNone), std::memory_order_relaxed);
			m_comboModifierHeld.store(false, std::memory_order_relaxed);
			m_comboThermalPaletteModifierHeld.store(false, std::memory_order_relaxed);
			m_thermalPaletteOffset.store(0, std::memory_order_relaxed);
			m_thermalExplicitPaletteOverride.store(-1, std::memory_order_relaxed);
			m_nucController.Reset();
		}
		if (!config) {
			m_lastBoundConfigKey.clear();
			m_channelConfiguredInitZoom.fill(-1.0f);
			m_activeChannelIndex = 0;
			m_activeChannelIndexAtomic.store(0, std::memory_order_relaxed);
			m_channelZoomInitialized.fill(false);
			m_hasAppliedZoomSettings = false;
			m_visionMode.store(static_cast<std::uint8_t>(ActiveVisionMode::kNone), std::memory_order_relaxed);
			m_comboModifierHeld.store(false, std::memory_order_relaxed);
			m_comboThermalPaletteModifierHeld.store(false, std::memory_order_relaxed);
			m_thermalPaletteOffset.store(0, std::memory_order_relaxed);
			m_thermalExplicitPaletteOverride.store(-1, std::memory_order_relaxed);
			m_nucController.Reset();
			m_zoomInputOwnsWheel.store(false, std::memory_order_relaxed);
			m_pendingWheelMilliNotches.store(0, std::memory_order_relaxed);
			m_zoomThrowLever.Reset();
			m_adsTransition.Reset();
			m_cameraOffsetBlend = 0.0f;
			m_lastAdsFovAdjustTarget = 0.0f;
			m_hasPrevWeapCamLocal = false;
			Rendering::ScopeRenderer::Get().ClearSubmeshFilters();
			Rendering::ScopeRenderer::Get().ClearThermalSnapshot();
			return;
		}

		const std::string key = config->ConfigKey();
		if (key != m_lastBoundConfigKey) {
			m_lastBoundConfigKey = key;
			++m_opticGeneration;
			m_activeChannelIndex = 0;
			m_activeChannelIndexAtomic.store(0, std::memory_order_relaxed);
			m_channelZoomInitialized.fill(false);
			m_channelConfiguredInitZoom.fill(-1.0f);
			const std::size_t chCount = std::min(config->GetChannelCount(), Foundation::ScopeConfig::kMaxChannels);
			for (std::size_t i = 0; i < chCount; ++i) {
				const float initZ = config->GetChannel(i).optics.initialZoom;
				m_channelZoomMemory[i] = initZ;
				m_channelConfiguredInitZoom[i] = initZ;
				m_channelZoomInitialized[i] = true;
			}
			m_targetZoom.store(config->optics.initialZoom, std::memory_order_relaxed);
			m_currentZoom.store(config->optics.initialZoom, std::memory_order_relaxed);
			m_pendingWheelMilliNotches.store(0, std::memory_order_relaxed);
			m_zoomThrowLever.SnapToMagnification(config->optics.initialZoom, config->optics.minZoom, config->optics.maxZoom);
			if (config->optics.thermalCapable && config->optics.thermalDefaultOn) {
				m_visionMode.store(static_cast<std::uint8_t>(ActiveVisionMode::kThermal), std::memory_order_relaxed);
			} else if (!config->optics.nightVisionCapable && !config->optics.thermalCapable) {
				m_visionMode.store(static_cast<std::uint8_t>(ActiveVisionMode::kNone), std::memory_order_relaxed);
			}
			m_thermalPaletteOffset.store(0, std::memory_order_relaxed);
			m_thermalExplicitPaletteOverride.store(-1, std::memory_order_relaxed);
			m_adsTransition.Reset();
			m_cameraOffsetBlend = 0.0f;
			m_lastAdsFovAdjustTarget = 0.0f;
			m_hasPrevRelDir = false;
			m_hasPrevWeapCamLocal = false;
			m_smoothedEyeOffsetX = 0.0f;
			m_smoothedEyeOffsetY = 0.0f;
		} else {
			const std::size_t chCount = std::min(config->GetChannelCount(), Foundation::ScopeConfig::kMaxChannels);
			if (m_activeChannelIndex >= chCount) {
				m_activeChannelIndex = 0;
				m_activeChannelIndexAtomic.store(0, std::memory_order_relaxed);
			}
			for (std::size_t i = 0; i < chCount; ++i) {
				const auto chOptics = config->GetChannel(i).optics;
				const float initZ = chOptics.initialZoom;
				if (!m_channelZoomInitialized[i] || std::abs(initZ - m_channelConfiguredInitZoom[i]) > 1e-4f) {
					m_channelConfiguredInitZoom[i] = initZ;
					m_channelZoomMemory[i] = initZ;
					m_channelZoomInitialized[i] = true;
					if (i == m_activeChannelIndex) {
						m_targetZoom.store(initZ, std::memory_order_relaxed);
						m_currentZoom.store(initZ, std::memory_order_relaxed);
						m_zoomThrowLever.SnapToMagnification(initZ, chOptics.minZoom, chOptics.maxZoom);
					}
				}
			}
		}
	}

	void ScopeStanceMachine::SetAuthoringDraft(std::optional<Foundation::ScopeConfig> draft, std::uint64_t generation)
	{
		{
			std::lock_guard lock(m_draftMutex);
			++m_draftRevision;
			m_pendingEditorAction.reset();
			m_completedEditorDraft.reset();
			m_draftGeneration = generation;
			if (draft.has_value()) {
				m_authoringDraft = std::make_shared<const Foundation::ScopeConfig>(std::move(*draft));
			} else {
				m_authoringDraft.reset();
			}
		}
		WeaponStateTracker::Get().MarkDirty();
	}

	bool ScopeStanceMachine::HasAuthoringDraft() const noexcept
	{
		std::lock_guard lock(m_draftMutex);
		return m_authoringDraft != nullptr;
	}

	std::shared_ptr<const Foundation::ScopeConfig> ScopeStanceMachine::GetAuthoringDraftSnapshot() const noexcept
	{
		std::lock_guard lock(m_draftMutex);
		return m_authoringDraft;
	}

	std::shared_ptr<const Foundation::ScopeConfig> ScopeStanceMachine::GetEffectiveConfig(
		const EquippedWeaponContext& equipment) const noexcept
	{
		std::lock_guard lock(m_draftMutex);
		if (m_authoringDraft && m_draftGeneration == equipment.generation) {
			if (equipment.ttsAlsoMatched && !m_authoringDraft->overrideTts) {
				return nullptr;
			}
			return m_authoringDraft;
		}
		return equipment.matchedConfig;
	}

	void ScopeStanceMachine::SetPendingEditorHoverPath(std::string path)
	{
		std::lock_guard lock(m_hoverMutex);
		if (m_pendingHoverPath != path) {
			m_pendingHoverPath = std::move(path);
			m_hoverPathDirty = true;
		}
	}

	void ScopeStanceMachine::SetPendingEditorHoverIsland(std::string nodePath, std::int32_t islandId)
	{
		std::lock_guard lock(m_hoverMutex);
		m_pendingHoverIslandNodePath = std::move(nodePath);
		m_pendingHoverIslandId = islandId;
	}

	void ScopeStanceMachine::QueueEditorMeshAction(EditorMeshActionRequest request)
	{
		std::lock_guard lock(m_draftMutex);
		m_pendingEditorAction = std::move(request);
	}

	std::optional<Foundation::ScopeConfig> ScopeStanceMachine::ConsumeCompletedEditorDraftUpdate(std::uint64_t generation)
	{
		std::lock_guard lock(m_draftMutex);
		if (generation != m_draftGeneration || !m_completedEditorDraft.has_value()) {
			return std::nullopt;
		}
		auto out = std::move(*m_completedEditorDraft);
		m_completedEditorDraft.reset();
		return out;
	}

	StanceDiagnostics ScopeStanceMachine::GetDiagnostics() const noexcept
	{
		std::lock_guard lock(m_diagMutex);
		return m_diagnostics;
	}

	bool ScopeStanceMachine::IsBlockingMenuOpen() const
	{
		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			return true;
		}
		return ui->GetMenuOpen("PauseMenu"sv) ||
		       ui->GetMenuOpen("PipboyMenu"sv) ||
		       ui->GetMenuOpen("WorkshopMenu"sv) ||
		       ui->GetMenuOpen("ExamineMenu"sv) ||
		       ui->GetMenuOpen("LoadingMenu"sv) ||
		       ui->GetMenuOpen("BarterMenu"sv) ||
		       ui->GetMenuOpen("ContainerMenu"sv) ||
		       ui->GetMenuOpen("TerminalMenu"sv) ||
		       ui->GetMenuOpen("DialogueMenu"sv) ||
		       ui->GetMenuOpen("VATSMenu"sv);
	}

	void ScopeStanceMachine::RefreshChannelCachesIfNeeded(const Foundation::ScopeConfig* cfg, RE::NiNode* weaponNode)
	{
		// 1. Built-in framework Side-Aim ESP keywords (Tull_Framework + SA Framework, resolved once after game data is ready)
		if (!m_builtinFrameworkKeywordsResolved) {
			m_builtinSideAimKeywords.clear();
			constexpr std::pair<std::string_view, std::uint32_t> kBuiltinSideAimForms[] = {
				{ "Tull_Framework.esp"sv, 0x000804u }, // Anims_Tull_45_Sight
				{ "SideAim.esp"sv, 0x000801u },        // an_45d
				{ "SideAim.esp"sv, 0x001742u }         // an_45d_bolt
			};
			for (const auto& [modFile, localId] : kBuiltinSideAimForms) {
				if (auto* form = Compat::LookupFormInMod(modFile, localId)) {
					if (const auto* kw = form->As<RE::BGSKeyword>()) {
						m_builtinSideAimKeywords.push_back(kw);
					}
				}
			}
			m_builtinFrameworkKeywordsResolved = true;
		}

		// 2. Global side-aim keywords (rebuilt only when FTSConfig.json generation changes)
		const auto globalGen = ScopeRepository::Get().GetGlobalConfigGeneration();
		if (m_cachedGlobalKwGen != globalGen) {
			m_cachedGlobalSideAimKeywords.clear();
			const auto globalCfg = ScopeRepository::Get().GetGlobalConfig();
			for (const auto& kwId : globalCfg.globalSideAimKeywords) {
				if (kwId.empty()) continue;
				if (auto* form = RE::TESForm::GetFormByEditorID(kwId)) {
					if (const auto* kw = form->As<RE::BGSKeyword>()) {
						m_cachedGlobalSideAimKeywords.push_back(kw);
					}
				}
			}
			m_cachedGlobalKwGen = globalGen;
		}

		// 3. Per-channel keyword & lightweight anchor node caches (rebuilt only when active config or weapon 3D changes)
		const auto weapPtr = reinterpret_cast<std::uintptr_t>(weaponNode);
		if (m_cachedChannelConfigPtr != cfg || m_cachedChannelWeaponPtr != weapPtr) {
			m_cachedChannels.clear();
			if (cfg) {
				const std::size_t chCount = std::min(cfg->GetChannelCount(), Foundation::ScopeConfig::kMaxChannels);
				m_cachedChannels.resize(chCount);
				for (std::size_t i = 0; i < chCount; ++i) {
					const auto ch = cfg->GetChannel(i);
					auto& dst = m_cachedChannels[i];

					for (const auto& kwId : ch.stanceRules.forbidPlayerKeywords) {
						if (kwId.empty()) continue;
						if (auto* form = RE::TESForm::GetFormByEditorID(kwId)) {
							if (const auto* kw = form->As<RE::BGSKeyword>()) {
								dst.forbidKeywords.push_back(kw);
							}
						}
					}
					if (!ch.stanceRules.requireAnimFlavorKeyword.empty() &&
						ch.stanceRules.requireAnimFlavorKeyword != "FTS_NONE") {
						dst.hasRequireFlavorKeyword = true;
						if (auto* form = RE::TESForm::GetFormByEditorID(ch.stanceRules.requireAnimFlavorKeyword)) {
							dst.requireFlavorKeyword = form->As<RE::BGSKeyword>();
						}
					}

					if (weaponNode) {
						if (!ch.meshRules.carrierNodePath.empty()) {
							if (auto* obj = ScopedMeshModifier::ResolveNiPath(weaponNode, ch.meshRules.carrierNodePath)) {
								if (auto* tri = obj->IsTriShape()) {
									dst.carrierShape.reset(tri);
								}
							}
						}
						if (!ch.meshRules.anchorNodePath.empty()) {
							if (auto* obj = ScopedMeshModifier::ResolveNiPath(weaponNode, ch.meshRules.anchorNodePath)) {
								dst.anchorNode.reset(obj);
							}
						}
						if (!dst.anchorNode) {
							if (dst.carrierShape) {
								dst.anchorNode.reset(dst.carrierShape.get());
							} else if (i == 0) {
								if (auto* legacyCenter = weaponNode->GetObjectByName("FTS:CenterPoint"sv)) {
									dst.anchorNode.reset(legacyCenter);
								}
							}
						}
						if (!ch.meshRules.builtinEyepiece.attachNodePath.empty()) {
							if (auto* obj = ScopedMeshModifier::ResolveNiPath(weaponNode, ch.meshRules.builtinEyepiece.attachNodePath)) {
								dst.builtinAttachNode.reset(obj);
							}
						}
						if (!dst.builtinAttachNode) {
							dst.builtinAttachNode = dst.anchorNode ? dst.anchorNode : RE::NiPointer<RE::NiAVObject>(weaponNode);
						}
						if (!dst.anchorNode) {
							dst.anchorNode.reset(weaponNode);
						}
						dst.hasExplicitSightAnchor =
							(dst.anchorNode.get() != weaponNode) || ch.meshRules.builtinEyepiece.enabled;
					}
				}
			}
			m_cachedChannelConfigPtr = cfg;
			m_cachedChannelWeaponPtr = weapPtr;
		}
	}

	bool ScopeStanceMachine::HasActorOrWeaponKeyword(
		RE::PlayerCharacter* player,
		const EquippedWeaponContext& weapCtx,
		const RE::BGSKeyword* kw) const noexcept
	{
		if (!kw) {
			return false;
		}
		if (player && player->HasKeyword(kw)) {
			return true;
		}
		if (weapCtx.instanceData && weapCtx.instanceData->keywords &&
			weapCtx.instanceData->keywords->HasKeyword(kw, weapCtx.instanceData)) {
			return true;
		}
		if (weapCtx.weapon && weapCtx.weapon->HasKeyword(kw)) {
			return true;
		}
		return false;
	}

	bool ScopeStanceMachine::IsGlobalSideAimKeywordActive(
		RE::PlayerCharacter* player,
		const EquippedWeaponContext& weapCtx) const
	{
		if (!player) {
			return false;
		}
		for (const auto* kw : m_builtinSideAimKeywords) {
			if (kw && HasActorOrWeaponKeyword(player, weapCtx, kw)) {
				return true;
			}
		}
		for (const auto* kw : m_cachedGlobalSideAimKeywords) {
			if (kw && HasActorOrWeaponKeyword(player, weapCtx, kw)) {
				return true;
			}
		}
		return false;
	}

	bool ScopeStanceMachine::IsChannelForbidKeywordActive(
		RE::PlayerCharacter* player,
		const EquippedWeaponContext& weapCtx,
		std::size_t channelIdx) const
	{
		if (!player || channelIdx >= m_cachedChannels.size()) {
			return false;
		}
		for (const auto* kw : m_cachedChannels[channelIdx].forbidKeywords) {
			if (kw && HasActorOrWeaponKeyword(player, weapCtx, kw)) {
				return true;
			}
		}
		return false;
	}

	bool ScopeStanceMachine::IsChannelAnimFlavorMatched(
		RE::PlayerCharacter* player,
		const EquippedWeaponContext& weapCtx,
		std::size_t channelIdx,
		const Foundation::StanceRuleSettings& stanceRules,
		int& outLayer1Specificity) const
	{
		outLayer1Specificity = 0;
		if (!player || channelIdx >= m_cachedChannels.size()) {
			return false;
		}
		const auto& cCache = m_cachedChannels[channelIdx];

		if (cCache.hasRequireFlavorKeyword) {
			if (!cCache.requireFlavorKeyword || !HasActorOrWeaponKeyword(player, weapCtx, cCache.requireFlavorKeyword)) {
				return false;
			}
			outLayer1Specificity += 2;
		}

		if (!stanceRules.requireAnimGraphBoolVar.empty()) {
			bool val = false;
			if (!Compat::ReadAnimGraphBool(player, RE::BSFixedString(stanceRules.requireAnimGraphBoolVar.c_str()), val)) {
				return false;
			}
			if (val != stanceRules.requireAnimGraphBoolValue) {
				return false;
			}
			outLayer1Specificity += 1;
		}

		return true;
	}


	void ScopeStanceMachine::TickMainThread()
	{
		StanceDiagnostics diag{};
		diag.inGame = m_inGame.load(std::memory_order_acquire);

		const auto nowTick = std::chrono::steady_clock::now();
		float dtMs = 16.67f;
		if (m_lastFrameTick != std::chrono::steady_clock::time_point{}) {
			dtMs = std::clamp(
				std::chrono::duration<float, std::milli>(nowTick - m_lastFrameTick).count(),
				0.2f,
				120.0f);
		}
		m_lastFrameTick = nowTick;

		auto hardResetAndRestore = [&]() {
			m_activeChannelNvCapable.store(false, std::memory_order_relaxed);
			m_activeChannelThermalCapable.store(false, std::memory_order_relaxed);
			m_activeChannelThermalNuc.store(false, std::memory_order_relaxed);
			m_zoomInputOwnsWheel.store(false, std::memory_order_relaxed);
			m_pendingWheelMilliNotches.store(0, std::memory_order_relaxed);
			m_submeshRequests.clear();
			m_adsTransition.Reset();
			m_cameraOffsetBlend = 0.0f;
			m_lastAdsFovAdjustTarget = 0.0f;
			m_hasPrevRelDir = false;
			m_smoothedEyeOffsetX = 0.0f;
			m_smoothedEyeOffsetY = 0.0f;
			ScopedMeshModifier::Get().RestoreBaselineState();
			Rendering::ScopeRenderer::Get().ClearFramePacket();
			Rendering::ScopeRenderer::Get().ClearSubmeshFilters();
			std::lock_guard lock(m_diagMutex);
			m_diagnostics = diag;
		};

		if (!diag.inGame) {
			ZoomDataController::Get().RestoreOriginal();
			hardResetAndRestore();
			return;
		}

		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* pcam = RE::PlayerCamera::GetSingleton();
		if (!player || !pcam) {
			ZoomDataController::Get().RestoreOriginal();
			hardResetAndRestore();
			return;
		}

		const auto& weapCtx = WeaponStateTracker::Get().RefreshOnMainThread();

		// Execute any queued ImGui Mesh Picker live-NiNode actions strictly on the Game Main Thread.
		{
			std::optional<EditorMeshActionRequest> pendingAction;
			std::uint64_t revision{};
			{
				std::lock_guard lock(m_draftMutex);
				if (m_pendingEditorAction.has_value()) {
					revision = m_draftRevision;
					pendingAction = std::move(*m_pendingEditorAction);
					m_pendingEditorAction.reset();
				}
			}
			if (pendingAction && pendingAction->generation == weapCtx.generation && weapCtx.weaponNode) {
				Foundation::ScopeConfig updated = std::move(pendingAction->draftSnapshot);
				const std::size_t chIdx = std::min(pendingAction->channelIndex, updated.GetChannelCount() - 1u);
				auto ch = updated.GetChannel(chIdx);
				bool mutated = false;
				auto addHideUnique = [&](const std::string& p) {
					if (!p.empty() && std::find(ch.meshRules.hideNodePaths.begin(),
							ch.meshRules.hideNodePaths.end(), p) == ch.meshRules.hideNodePaths.end()) {
						ch.meshRules.hideNodePaths.push_back(p);
					}
				};

				switch (pendingAction->type) {
				case EditorMeshActionType::kFindOverlappingSiblings:
					for (const auto& ovPath : WeaponStateTracker::Get().FindOverlappingTransparentSiblings(pendingAction->targetMeshPath)) {
						addHideUnique(ovPath);
						mutated = true;
					}
					break;

				case EditorMeshActionType::kSnapProceduralDiscToMesh:
				{
					auto& mr = ch.meshRules;
					auto& be = mr.builtinEyepiece;
					mr.carrierNodePath.clear();
					ch.optics.legacy2DMode = false;
					be.enabled = true;
					be.showHousingRing = !pendingAction->isGlassOrEffectMesh;
					addHideUnique(pendingAction->targetMeshPath);
					if (pendingAction->isGlassOrEffectMesh) {
						for (const auto& ovPath : WeaponStateTracker::Get().FindOverlappingTransparentSiblings(pendingAction->targetMeshPath)) {
							addHideUnique(ovPath);
						}
					}

					std::string parentPath;
					if (const auto slashPos = pendingAction->targetMeshPath.rfind('/'); slashPos != std::string::npos) {
						parentPath = pendingAction->targetMeshPath.substr(0, slashPos);
					}
					if (parentPath.ends_with("ReticleNode")) {
						if (const auto upPos = parentPath.rfind('/'); upPos != std::string::npos) {
							parentPath = parentPath.substr(0, upPos);
						}
					}
					be.attachNodePath = parentPath;
					be.localRotation = { 0.0f, 0.0f, 0.0f };

					ScopedMeshModifier::Get().RefreshAnchorWorldTransforms();
					const RE::NiAVObject* attachNode = !be.attachNodePath.empty()
						? ScopedMeshModifier::ResolveNiPath(weapCtx.weaponNode.get(), be.attachNodePath)
						: nullptr;
					if (!attachNode) {
						attachNode = weapCtx.weaponNode.get();
					}
					if (auto* targetObj = ScopedMeshModifier::ResolveNiPath(weapCtx.weaponNode.get(), pendingAction->targetMeshPath)) {
						RE::NiPoint3 worldCenter = targetObj->world.translate;
						float worldRadius = 1.70f;
						if (const auto* tri = targetObj->IsTriShape()) {
							Compat::GetTriShapeWorldBound(tri, worldCenter, worldRadius);
						}
						const RE::NiPoint3 localPt = Compat::TransformWorldToLocal(attachNode->world, worldCenter);
						be.localOffset = { localPt.x, localPt.y, localPt.z };

						const float attachScale = std::max(attachNode->world.scale, 0.01f);
						if (worldRadius > 0.15f) {
							const float localR = worldRadius / attachScale;
							be.innerRadius = std::clamp(localR > 2.6f ? 1.72f : localR, 0.35f, 4.50f);
							be.outerRadius = std::max(be.outerRadius, be.innerRadius + 0.30f);
						}
					}
					mutated = true;
					break;
				}

				case EditorMeshActionType::kPunchMonolithicBoreOnMesh:
				{
					Foundation::ScopeConfig tempChannelCfg{};
					tempChannelCfg.meshRules = ch.meshRules;
					tempChannelCfg.optics = ch.optics;
					tempChannelCfg.zoomData = ch.zoomData;
					if (ScopedMeshModifier::ConfigureOpticSubtreeBorePunch(
							weapCtx.weaponNode.get(),
							weapCtx.cameraNode.get(),
							weapCtx.instanceData,
							pendingAction->targetMeshPath,
							tempChannelCfg)) {
						ch.meshRules = std::move(tempChannelCfg.meshRules);
						ch.optics.legacy2DMode = tempChannelCfg.optics.legacy2DMode;
						mutated = true;
					}
					break;
				}

				case EditorMeshActionType::kSnapEyepieceToSightline:
				{
					auto& be = ch.meshRules.builtinEyepiece;
					ScopedMeshModifier::Get().RefreshAnchorWorldTransforms();
					const RE::NiAVObject* attach = !be.attachNodePath.empty()
						? ScopedMeshModifier::ResolveNiPath(weapCtx.weaponNode.get(), be.attachNodePath)
						: nullptr;
					if (!attach) {
						const auto attachPtr = ScopedMeshModifier::Get().GetResolvedBuiltinAttachNode();
						attach = attachPtr ? attachPtr.get() : weapCtx.weaponNode.get();
					}

					const bool inNativeAds =
						(player->gunState == RE::GUN_STATE::kSighted || player->gunState == RE::GUN_STATE::kFireSighted);

					RE::NiPoint3 targetWorld{};
					bool foundRailAnchor = false;
					if (!inNativeAds) {
						for (const auto& hidePath : ch.meshRules.hideNodePaths) {
							if (auto* obj = ScopedMeshModifier::ResolveNiPath(weapCtx.weaponNode.get(), hidePath)) {
								if (const auto* tri = obj->IsTriShape()) {
									RE::NiPoint3 triCenter{};
									float triRadius = 0.0f;
									Compat::GetTriShapeWorldBound(tri, triCenter, triRadius);
									if (triRadius > 0.05f) {
										targetWorld = triCenter;
										foundRailAnchor = true;
										break;
									}
								}
							}
						}
						if (!foundRailAnchor) {
							if (auto* sightNode = weapCtx.weaponNode->GetObjectByName("_SightNode"sv)) {
								targetWorld = sightNode->world.translate;
								foundRailAnchor = true;
							}
						}
					}
					if (!foundRailAnchor) {
						Foundation::Vec3 cPos{}, cRight{}, cFwd{}, cUp{};
						Compat::GetFirstPersonCameraBasis(weapCtx.cameraNode.get(), cPos, cRight, cFwd, cUp);
						if (inNativeAds && weapCtx.instanceData) {
							Foundation::ZoomDataSettings liveZ{};
							if (ZoomDataController::Get().ReadCurrentLiveZoom(weapCtx.instanceData, liveZ)) {
								cPos = cPos + cRight * liveZ.offsetX + cFwd * liveZ.offsetY + cUp * liveZ.offsetZ;
							}
						}
						targetWorld = {
							cPos.x + cFwd.x * 14.0f,
							cPos.y + cFwd.y * 14.0f,
							cPos.z + cFwd.z * 14.0f
						};
					}
					const RE::NiPoint3 localPt = Compat::TransformWorldToLocal(attach->world, targetWorld);
					be.localOffset = { localPt.x, localPt.y, localPt.z };
					mutated = true;
					break;
				}

				default:
					break;
				}

				if (mutated) {
					std::lock_guard lock(m_draftMutex);
					if (revision == m_draftRevision) {
						m_authoringDraft = std::make_shared<const Foundation::ScopeConfig>(updated);
						m_draftGeneration = weapCtx.generation;
						m_completedEditorDraft = std::move(updated);
						WeaponStateTracker::Get().MarkDirty();
					}
				}
			}
		}

		// Apply queued Visual Mesh Picker & Island hover-blink preview safely on the Game Main Thread (never from Present/WndProc)
		std::string hoveredIslandNode;
		std::int32_t hoveredIslandId = -1;
		{
			std::string hoverPath;
			bool shouldUpdateHover = false;
			{
				std::lock_guard lock(m_hoverMutex);
				if (m_hoverPathDirty || !m_pendingHoverPath.empty()) {
					hoverPath = m_pendingHoverPath;
					m_hoverPathDirty = false;
					shouldUpdateHover = true;
				}
				hoveredIslandNode = m_pendingHoverIslandNodePath;
				hoveredIslandId = m_pendingHoverIslandId;
			}
			if (shouldUpdateHover && weapCtx.weaponNode) {
				ScopedMeshModifier::Get().UpdateEditorHoverPreview(weapCtx.weaponNode.get(), hoverPath);
			}
		}

		// Hold immutable shared_ptr directly (zero per-frame ScopeConfig deep copy)
		const auto activeCfgPtr = weapCtx.hasGun
			? GetEffectiveConfig(weapCtx)
			: std::shared_ptr<const Foundation::ScopeConfig>{};
		const bool hasCfg = (activeCfgPtr != nullptr);

		diag.hasConfig = hasCfg;
		if (!hasCfg || !weapCtx.weaponNode || !weapCtx.cameraNode || !weapCtx.instanceData) {
			ZoomDataController::Get().RestoreOriginal();
			hardResetAndRestore();
			return;
		}
		const Foundation::ScopeConfig& activeCfg = *activeCfgPtr;
		RefreshChannelCachesIfNeeded(activeCfgPtr.get(), weapCtx.weaponNode.get());

		const std::size_t totalChannels = std::min(activeCfg.GetChannelCount(), m_cachedChannels.size());
		if (totalChannels == 0) {
			ZoomDataController::Get().RestoreOriginal();
			hardResetAndRestore();
			return;
		}
		if (m_activeChannelIndex >= totalChannels) {
			m_activeChannelIndex = 0;
			m_activeChannelIndexAtomic.store(0, std::memory_order_relaxed);
		}
		diag.totalChannels = static_cast<std::uint32_t>(totalChannels);

		// Evaluating stance gates
		const bool forceAim = m_forceAimInEditor.load(std::memory_order_relaxed);
		diag.isFirstPerson = !player->IsInThirdPerson();
		const bool nativeADS = (player->gunState == RE::GUN_STATE::kSighted || player->gunState == RE::GUN_STATE::kFireSighted);
		diag.isInADS = nativeADS || forceAim;
		const bool enteredAdsEdge = (!m_prevInADS && diag.isInADS);
		m_prevInADS = diag.isInADS;
		if (enteredAdsEdge && activeCfg.IsLegacyKeywordPatch() && !activeCfg.legacyKeywordEditorID.empty()) {
			if (ScopeRepository::Get().FindLegacyKeywordCandidates(activeCfg.legacyKeywordEditorID).size() > 1) {
				WeaponStateTracker::Get().MarkDirty();
			}
		}
		diag.blockedByMenu = IsBlockingMenuOpen();

		// Compute fp3D camera basis & continuous ZoomData.cameraOffset blend first (shared by all channels)
		if (nativeADS && std::isfinite(pcam->fovAdjustTarget) && std::abs(pcam->fovAdjustTarget) >= 0.35f) {
			m_lastAdsFovAdjustTarget = pcam->fovAdjustTarget;
		}
		m_cameraOffsetBlend = Foundation::StepCameraOffsetBlendWeight(
			m_cameraOffsetBlend,
			dtMs,
			diag.isInADS,
			forceAim,
			pcam->fovAdjustCurrent,
			m_lastAdsFovAdjustTarget);
		diag.cameraOffsetBlend = m_cameraOffsetBlend;

		Foundation::Vec3 boneCamPos{};
		Foundation::Vec3 camRight{};
		Foundation::Vec3 camFwd{};
		Foundation::Vec3 camUp{};
		Compat::GetFirstPersonCameraBasis(weapCtx.cameraNode.get(), boneCamPos, camRight, camFwd, camUp);

		Foundation::Vec3 zOffWorld{ 0.0f, 0.0f, 0.0f };
		if (weapCtx.instanceData && weapCtx.instanceData->zoomData) {
			const auto& zOff = weapCtx.instanceData->zoomData->zoomData.cameraOffset;
			zOffWorld = camRight * zOff.x + camFwd * zOff.y + camUp * zOff.z;
		}
		const Foundation::Vec3 camPos = boneCamPos + zOffWorld * m_cameraOffsetBlend;

		// Calibrate bind-pose-invariant signed weapon roll in [-180, +180] per weapon 3D instance
		const auto currentWeapPtr = reinterpret_cast<std::uintptr_t>(weapCtx.weaponNode.get());
		if (currentWeapPtr != m_calibratedRollWeaponPtr) {
			m_calibratedRollWeaponPtr = currentWeapPtr;
			m_hasCalibratedWeaponUpAxis = false;
			m_hasPrevWeapCamLocal = false;
		}
		const auto& weapRot = weapCtx.weaponNode->world.rotate;
		const Foundation::Vec3 weapAxes[3] = {
			{ weapRot.entry[0][0], weapRot.entry[0][1], weapRot.entry[0][2] },
			{ weapRot.entry[1][0], weapRot.entry[1][1], weapRot.entry[1][2] },
			{ weapRot.entry[2][0], weapRot.entry[2][1], weapRot.entry[2][2] }
		};
		const float unsignedRollDeg = Foundation::ComputeBindPoseInvariantRollDegrees(
			camRight, camUp, weapAxes[0], weapAxes[1], weapAxes[2]);
		// Only lock the weapon's upright axis during steady upright ADS so hipfire/draw animations cannot lock a wrong axis.
		if (!m_hasCalibratedWeaponUpAxis && nativeADS && unsignedRollDeg < 15.0f) {
			m_hasCalibratedWeaponUpAxis = Foundation::TryCalibrateWeaponUpAxis(
				camFwd, camUp, weapAxes[0], weapAxes[1], weapAxes[2], m_weaponUpAxisIdx, m_weaponUpAxisSign);
		}
		const float signedRollDeg = m_hasCalibratedWeaponUpAxis
			? Foundation::ComputeSignedWeaponRollFromUpAxis(camRight, camUp, weapAxes[m_weaponUpAxisIdx] * m_weaponUpAxisSign)
			: unsignedRollDeg;
		diag.currentRollDegrees = unsignedRollDeg;
		diag.currentSignedRollDegrees = signedRollDeg;
		diag.calibratedSignedRoll = m_hasCalibratedWeaponUpAxis;

		// Transverse weapon slew speed (used to prevent mid-raise sweep flashes across Top Piggyback RMRs)
		float transverseSlewSpeed = 0.0f;
		{
			const Foundation::Vec3 wRel{
				weapCtx.weaponNode->world.translate.x - weapCtx.cameraNode->world.translate.x,
				weapCtx.weaponNode->world.translate.y - weapCtx.cameraNode->world.translate.y,
				weapCtx.weaponNode->world.translate.z - weapCtx.cameraNode->world.translate.z
			};
			const Foundation::Vec3 wCamLocal{
				Foundation::Dot(wRel, camRight),
				Foundation::Dot(wRel, camUp),
				Foundation::Dot(wRel, camFwd)
			};
			if (m_hasPrevWeapCamLocal && dtMs > 0.1f) {
				const float dx = wCamLocal.x - m_prevWeapCamLocal.x;
				const float dy = wCamLocal.y - m_prevWeapCamLocal.y;
				transverseSlewSpeed = std::sqrt(dx * dx + dy * dy) / (dtMs * 0.001f);
			}
			m_prevWeapCamLocal = wCamLocal;
			m_hasPrevWeapCamLocal = true;
		}

		// Helper to refresh world transforms from weaponNode down to a channel anchor/attach node
		auto refreshNodeChain = [&](RE::NiAVObject* leaf) noexcept {
			if (!leaf || leaf == weapCtx.weaponNode.get()) {
				return;
			}
			RE::NiAVObject* chain[20]{};
			std::size_t depth = 0;
			for (auto* cur = leaf; cur && cur != weapCtx.weaponNode.get() && depth < std::size(chain); cur = cur->parent) {
				chain[depth++] = cur;
			}
			for (std::size_t i = depth; i > 0; --i) {
				auto* n = chain[i - 1];
				if (n && n->parent) {
					n->world = Compat::ComposeNiTransformsFO4(n->parent->world, n->local);
				}
			}
		};

		ScopedMeshModifier::Get().RefreshAnchorWorldTransforms();
		const bool globalSideAimActive = IsGlobalSideAimKeywordActive(player, weapCtx);

		// Multi-channel selection (keyword filter + 3D eyebox gate)
		struct ChannelEval
		{
			bool blockedBySideAim{ false };
			bool blockedByAnimFlavor{ false };
			bool blockedByGeo{ true };
			int layer1Specificity{ 0 };
			float radialMissUnits{ 0.0f };
			float offAxisDeg{ 0.0f };
			float ocularRadiusUnits{ 1.70f };
			float enterUnits{ 0.0f };
			float exitUnits{ 0.0f };
			float deltaRollDeg{ 0.0f };
			RE::NiPoint3 anchorWorld{};
			RE::NiPoint3 swayTrackWorld{};
		};

		std::array<ChannelEval, Foundation::ScopeConfig::kMaxChannels> evals{};
		std::size_t bestEligibleChannel = totalChannels;
		int bestSpecificity = -1;
		float bestScore = 1e9f;

		for (std::size_t c = 0; c < totalChannels; ++c) {
			const auto ch = activeCfg.GetChannel(c);
			const auto& cCache = m_cachedChannels[c];
			auto& ev = evals[c];

			// Layer 1: Explicit keyword & AnimGraph filter
			ev.blockedByAnimFlavor = !IsChannelAnimFlavorMatched(player, weapCtx, c, ch.stanceRules, ev.layer1Specificity);
			const bool isExplicitOrSecondary =
				(c > 0) || (ev.layer1Specificity > 0) || (std::abs(ch.stanceRules.baselineRollDegrees) >= 18.0f);
			ev.blockedBySideAim =
				IsChannelForbidKeywordActive(player, weapCtx, c) ||
				(globalSideAimActive && !isExplicitOrSecondary);

			// Layer 2: Calibrated fp3D ocular center, radius, radial miss distance, and relative roll
			RE::NiAVObject* chAnchor = cCache.anchorNode ? cCache.anchorNode.get() : weapCtx.weaponNode.get();
			RE::NiAVObject* chAttach = cCache.builtinAttachNode ? cCache.builtinAttachNode.get() : chAnchor;
			if (c == m_activeChannelIndex) {
				if (const auto resolvedA = ScopedMeshModifier::Get().GetResolvedAnchorNode()) {
					chAnchor = resolvedA.get();
				}
				if (const auto resolvedB = ScopedMeshModifier::Get().GetResolvedBuiltinAttachNode()) {
					chAttach = resolvedB.get();
				}
			} else {
				refreshNodeChain(chAnchor);
				if (chAttach != chAnchor) {
					refreshNodeChain(chAttach);
				}
			}

			ev.anchorWorld = chAnchor->world.translate;
			ev.swayTrackWorld = chAnchor->world.translate;
			ev.ocularRadiusUnits = 1.70f;
			const bool hasBoundCarrier = (cCache.carrierShape != nullptr) ||
				((c == m_activeChannelIndex) && ScopedMeshModifier::Get().GetResolvedCarrierShape() != nullptr);
			const bool isLegacy2DOrNoCarrier =
				ch.optics.legacy2DMode ||
				((c == 0) && !activeCfg.legacyKeywordEditorID.empty() && !ch.meshRules.builtinEyepiece.enabled && !hasBoundCarrier);
			if (isLegacy2DOrNoCarrier) {
				ev.anchorWorld = {
					camPos.x + camFwd.x * 20.0f,
					camPos.y + camFwd.y * 20.0f,
					camPos.z + camFwd.z * 20.0f
				};
			} else if (ch.meshRules.builtinEyepiece.enabled) {
				const auto& off = ch.meshRules.builtinEyepiece.localOffset;
				ev.anchorWorld = Compat::TransformLocalToWorld(chAttach->world, RE::NiPoint3{ off[0], off[1], off[2] });
				ev.swayTrackWorld = ev.anchorWorld;
				ev.ocularRadiusUnits = ch.meshRules.builtinEyepiece.BoundingRadius() * std::max(chAttach->world.scale, 0.01f);
			} else if (const auto* anchorTri = chAnchor->IsTriShape()) {
				RE::NiPoint3 triCenter{};
				float triRadius = 0.0f;
				Compat::GetTriShapeWorldBound(anchorTri, triCenter, triRadius);
				if (triRadius > 0.01f) {
					ev.anchorWorld = triCenter;
					ev.swayTrackWorld = triCenter;
					ev.ocularRadiusUnits = triRadius;
				}
			} else if (!cCache.hasExplicitSightAnchor) {
				ev.anchorWorld = {
					camPos.x + camFwd.x * 18.0f,
					camPos.y + camFwd.y * 18.0f,
					camPos.z + camFwd.z * 18.0f
				};
			}

			const Foundation::Vec3 chScopePos{ ev.anchorWorld.x, ev.anchorWorld.y, ev.anchorWorld.z };
			const bool checkLateral = (!isLegacy2DOrNoCarrier && cCache.hasExplicitSightAnchor);
			if (checkLateral) {
				float fwdDist = 0.0f;
				ev.radialMissUnits = Foundation::DistancePointToRay(camPos, camFwd, chScopePos, fwdDist);
				if (fwdDist < -25.0f) {
					ev.radialMissUnits = 999.0f;
				}
				ev.offAxisDeg = Foundation::ComputeOffAxisAngleDegrees(camPos, camFwd, chScopePos);

				// While actively rendering this channel, cross-check against the render thread's synchronized
				// DrawWorld::sp1stPersonCamera projected lens center so 1-frame main-thread camera/skeleton phase lag
				// during walking or mouse turns never trips a false off-axis lock.
				if (c == m_activeChannelIndex &&
					m_adsTransition.GetPhase() != Foundation::ScopeAdsPhase::kHipfire &&
					Rendering::ScopeRenderer::Get().GetTotalScopeRenders() > 0) {
					const auto& renderer = Rendering::ScopeRenderer::Get();
					const UINT rw = renderer.GetLastRenderWidth();
					const UINT rh = renderer.GetLastRenderHeight();
					const float rAspect = (rw > 0 && rh > 0)
						? (static_cast<float>(rw) / static_cast<float>(rh))
						: Foundation::kReferenceAspectRatio;
					const auto rFov = Compat::QueryLiveCameraFovState(pcam, rAspect);
					const float tanH = std::max(rFov.tanHalfFppH, 0.05f);
					const float tanV = tanH / std::max(rFov.liveAspectRatio, 0.25f);
					const float ndcX = (renderer.GetLastRenderedCenterX() - 0.5f) * 2.0f;
					const float ndcY = (0.5f - renderer.GetLastRenderedCenterY()) * 2.0f;
					const float renderedOffAxisDeg = std::atan(std::hypot(ndcX * tanH, ndcY * tanV)) * (180.0f / std::numbers::pi_v<float>);
					if (std::isfinite(renderedOffAxisDeg)) {
						ev.offAxisDeg = std::min(ev.offAxisDeg, renderedOffAxisDeg);
						const float syncedRadial = std::tan(renderedOffAxisDeg * (std::numbers::pi_v<float> / 180.0f)) * std::max(fwdDist, 14.0f);
						ev.radialMissUnits = std::min(ev.radialMissUnits, syncedRadial);
					}
				}
			} else {
				ev.radialMissUnits = 0.0f;
				ev.offAxisDeg = 0.0f;
			}

			ev.deltaRollDeg = m_hasCalibratedWeaponUpAxis
				? std::abs(Foundation::WrapDegrees180(signedRollDeg - ch.stanceRules.baselineRollDegrees))
				: std::abs(unsignedRollDeg - std::abs(ch.stanceRules.baselineRollDegrees));

			Foundation::HysteresisLockConfig lockCfg{};
			lockCfg.enabled = ch.stanceRules.enableGeometricSafetyLock && !forceAim;
			lockCfg.baselineRollDegrees = ch.stanceRules.baselineRollDegrees;
			lockCfg.maxRollDegrees = ch.stanceRules.maxRollDegrees;
			lockCfg.maxOffAxisDegrees = ch.stanceRules.maxOffAxisDegrees;
			lockCfg.checkOffAxis = checkLateral;
			lockCfg.useEyeboxCylinder = ch.stanceRules.useEyeboxCylinderGate && checkLateral;
			lockCfg.ocularRadiusUnits = ev.ocularRadiusUnits;
			lockCfg.eyeboxSelectionScale = ch.stanceRules.eyeboxSelectionScale;
			Foundation::ComputeEyeboxCylinderThresholds(
				lockCfg.ocularRadiusUnits, lockCfg.eyeboxSelectionScale, ev.enterUnits, ev.exitUnits);

			const bool wasLocked = (c != m_activeChannelIndex) || m_adsTransition.IsGeometricLocked();
			ev.blockedByGeo = Foundation::EvaluateChannelPoseLockWithHysteresis(
				m_hasCalibratedWeaponUpAxis ? signedRollDeg : unsignedRollDeg,
				m_hasCalibratedWeaponUpAxis,
				ev.radialMissUnits,
				ev.offAxisDeg,
				wasLocked,
				lockCfg);

			// Prevent 1-2 frame mid-raise sweep flashes across a Top Piggyback RMR while weapon is still slewing rapidly
			if (lockCfg.enabled && totalChannels > 1 && wasLocked && ev.layer1Specificity == 0 && transverseSlewSpeed > 20.0f) {
				ev.blockedByGeo = true;
			}

			if (!ev.blockedBySideAim && !ev.blockedByAnimFlavor && !ev.blockedByGeo) {
				const float normDist = ev.radialMissUnits / std::max(ev.ocularRadiusUnits, 1.05f);
				const float score = normDist - ((c == m_activeChannelIndex) ? 0.30f : 0.0f);
				if (ev.layer1Specificity > bestSpecificity ||
					(ev.layer1Specificity == bestSpecificity && score < bestScore)) {
					bestSpecificity = ev.layer1Specificity;
					bestScore = score;
					bestEligibleChannel = c;
				}
			}
		}

		// Determine winning channel (with Workbench Force-ADS Preview override support)
		const std::int32_t previewOverride = m_editorPreviewChannelOverride.load(std::memory_order_relaxed);
		std::size_t winningChannel = m_activeChannelIndex;
		if (forceAim && previewOverride >= 0 && static_cast<std::size_t>(previewOverride) < totalChannels) {
			winningChannel = static_cast<std::size_t>(previewOverride);
		} else if (bestEligibleChannel < totalChannels) {
			winningChannel = bestEligibleChannel;
		} else if (totalChannels > 1) {
			// Even while in hipfire (before ADS unlocks), if one channel uniquely satisfies Layer 1 explicit stance
			// (e.g. QMW / Tullius / SpecterDR keyword switched), pre-bind it so ZoomData & meshes are ready on frame 0.
			for (std::size_t c = 0; c < totalChannels; ++c) {
				if (!evals[c].blockedBySideAim && !evals[c].blockedByAnimFlavor && evals[c].layer1Specificity > 0) {
					winningChannel = c;
					break;
				}
			}
		}

		// Atomic channel switch: save old channel target zoom, rebind ScopedMeshModifier (restores old channel meshes first), restore new channel zoom
		if (winningChannel != m_activeChannelIndex) {
			if (m_activeChannelIndex < Foundation::ScopeConfig::kMaxChannels) {
				m_channelZoomMemory[m_activeChannelIndex] = m_targetZoom.load(std::memory_order_relaxed);
				m_channelZoomInitialized[m_activeChannelIndex] = true;
			}
			m_activeChannelIndex = winningChannel;
			++m_opticGeneration;
			m_activeChannelIndexAtomic.store(winningChannel, std::memory_order_relaxed);

			const auto newCh = activeCfg.GetChannel(winningChannel);
			const bool allowLegacyAuto =
				(winningChannel == 0) && !activeCfg.legacyKeywordEditorID.empty() && !newCh.optics.legacy2DMode;
			ScopedMeshModifier::Get().BindWeaponTree(weapCtx.weaponNode.get(), newCh.meshRules, allowLegacyAuto);
			ScopedMeshModifier::Get().RefreshAnchorWorldTransforms();

			const float newMinZ = std::max(0.25f, newCh.optics.minZoom);
			const float newMaxZ = std::max(newMinZ, newCh.optics.maxZoom);
			const float rawNextZoom = (winningChannel < Foundation::ScopeConfig::kMaxChannels && m_channelZoomInitialized[winningChannel])
				? m_channelZoomMemory[winningChannel]
				: newCh.optics.initialZoom;
			const float nextZoom = std::clamp(rawNextZoom, newMinZ, newMaxZ);
			m_targetZoom.store(nextZoom, std::memory_order_relaxed);
			m_currentZoom.store(nextZoom, std::memory_order_relaxed);
			m_pendingWheelMilliNotches.store(0, std::memory_order_relaxed);
			m_zoomThrowLever.SnapToMagnification(nextZoom, newMinZ, newMaxZ);
			m_hasPrevRelDir = false;
			m_hasAppliedZoomSettings = false;
		}

		const auto activeCh = activeCfg.GetChannel(m_activeChannelIndex);
		m_activeChannelNvCapable.store(activeCh.optics.nightVisionCapable, std::memory_order_relaxed);
		m_activeChannelThermalCapable.store(activeCh.optics.thermalCapable, std::memory_order_relaxed);
		m_activeChannelThermalNuc.store(activeCh.optics.thermalNucShutter, std::memory_order_relaxed);

		// Background 4 Hz thermal ledger observation while hipfiring a weapon with any thermal-capable channel
		bool anyThermalCapable = false;
		float maxThermalCooling = 25.0f;
		const std::size_t totalChCount = std::min(activeCfg.GetChannelCount(), Foundation::ScopeConfig::kMaxChannels);
		for (std::size_t ci = 0; ci < totalChCount; ++ci) {
			const auto chView = activeCfg.GetChannel(ci);
			if (chView.optics.thermalCapable) {
				anyThermalCapable = true;
				maxThermalCooling = std::max(maxThermalCooling, chView.optics.thermalCoolingSeconds);
			}
		}
		const auto nowSteady = std::chrono::steady_clock::now();
		const double nowSec = std::chrono::duration<double>(nowSteady - m_startClock).count();
		const auto nowTickMs = static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::milliseconds>(nowSteady - m_startClock).count()) + 1ull;
		const auto& activeEval = evals[m_activeChannelIndex];
		diag.activeChannelIndex = static_cast<std::uint32_t>(m_activeChannelIndex);
		diag.blockedByBolt = activeCh.optics.disableDuringBolt && WeaponStateTracker::Get().IsBoltCycling();
		diag.blockedBySideAimKeyword = forceAim ? false : activeEval.blockedBySideAim;
		diag.blockedByAnimFlavor = forceAim ? false : activeEval.blockedByAnimFlavor;
		diag.blockedByGeometricLock = forceAim ? false : activeEval.blockedByGeo;
		diag.currentOffAxisDegrees = activeEval.offAxisDeg;
		diag.currentDeltaRollDegrees = activeEval.deltaRollDeg;
		diag.currentRadialMissUnits = activeEval.radialMissUnits;
		diag.currentEyeboxEnterUnits = activeEval.enterUnits;
		diag.currentEyeboxExitUnits = activeEval.exitUnits;
		m_adsTransition.SetGeometricLocked(diag.blockedByGeometricLock);

		// Manage ZoomData & vanilla ScopeMenu suppression:
		// - Active eligible stance: apply FTS channel ZoomData.
		// - External side-aim / anim-flavor stance (e.g. SideAim.dll / TullFramework.dll 45-deg canted sight):
		//  suspend FTS writes without ripping away the isolated transient BGSZoomData or re-enabling vanilla kHasScope.
		// - Hard abort (3rd-person / blocking menu): restore original ZoomData & kHasScope completely.
		const bool hardBlocked = !diag.isFirstPerson || diag.blockedByMenu;
		const bool stanceEligible = !hardBlocked && !diag.blockedBySideAimKeyword && !diag.blockedByAnimFlavor;
		if (stanceEligible) {
			ZoomDataController::Get().ApplyForActiveWeapon(
				weapCtx.instanceData,
				activeCh.zoomData,
				activeCh.zoomData.suppressVanillaScopeMenu);

			const bool zoomChanged = !m_hasAppliedZoomSettings ||
				m_lastAppliedZoomSettings.enableOverwrite != activeCh.zoomData.enableOverwrite ||
				m_lastAppliedZoomSettings.offsetMode != activeCh.zoomData.offsetMode ||
				std::abs(m_lastAppliedZoomSettings.fovMult - activeCh.zoomData.fovMult) > 1e-4f ||
				std::abs(m_lastAppliedZoomSettings.offsetX - activeCh.zoomData.offsetX) > 1e-4f ||
				std::abs(m_lastAppliedZoomSettings.offsetY - activeCh.zoomData.offsetY) > 1e-4f ||
				std::abs(m_lastAppliedZoomSettings.offsetZ - activeCh.zoomData.offsetZ) > 1e-4f;
			if (zoomChanged) {
				m_lastAppliedZoomSettings = activeCh.zoomData;
				m_hasAppliedZoomSettings = true;
				if (nativeADS) {
					player->SetInIronSightsImpl(false);
					player->SetInIronSightsImpl(true);
				}
			}
		} else if (!hardBlocked) {
			ZoomDataController::Get().SuspendForExternalStance(
				weapCtx.instanceData,
				activeCh.zoomData.suppressVanillaScopeMenu);
			m_hasAppliedZoomSettings = false;
		} else {
			ZoomDataController::Get().RestoreOriginal();
			m_hasAppliedZoomSettings = false;
		}

		const auto resolvedAnchorPtr = ScopedMeshModifier::Get().GetResolvedAnchorNode();
		const auto carrierShapePtr = ScopedMeshModifier::Get().GetResolvedCarrierShape();
		auto* anchorNode = resolvedAnchorPtr ? resolvedAnchorPtr.get() : weapCtx.weaponNode.get();
		auto* carrierShape = carrierShapePtr.get();
		const RE::NiPoint3 anchorWorld = activeEval.anchorWorld;
		const RE::NiPoint3 swayTrackWorld = activeEval.swayTrackWorld;
		const Foundation::Vec3 scopePos{ anchorWorld.x, anchorWorld.y, anchorWorld.z };

		const bool hardAbort = !diag.isFirstPerson || diag.blockedByMenu;
		const bool eyeReliefReady =
			forceAim ||
			activeCh.optics.legacy2DMode ||
			(m_adsTransition.GetPhase() != Foundation::ScopeAdsPhase::kHipfire) ||
			(m_cameraOffsetBlend >= 0.78f);
		const bool softGatesOpen =
			!diag.blockedByBolt &&
			!diag.blockedBySideAimKeyword &&
			!diag.blockedByAnimFlavor &&
			!diag.blockedByGeometricLock &&
			eyeReliefReady;

		bool animGraphSighted = WeaponStateTracker::Get().IsAnimGraphSighted();
		if (!animGraphSighted) {
			bool bGraphIronSights = false;
			if (Compat::ReadAnimGraphBool(player, RE::BSFixedString("bInIronSights"), bGraphIronSights)) {
				animGraphSighted = bGraphIronSights;
			}
		}

		Foundation::AdsTransitionTiming transTiming{};
		transTiming.enterDelayMs = forceAim ? 0u : activeCh.optics.enterDelayMs;
		transTiming.enterFadeMs = forceAim ? 0u : activeCh.optics.enterFadeMs;
		transTiming.exitFadeMs = forceAim ? 0u : activeCh.optics.exitFadeMs;
		const float fastExitOffAxis = std::max(5.8f, activeCh.stanceRules.maxOffAxisDegrees * 0.55f);
		if (!forceAim && !diag.isInADS &&
			(m_cameraOffsetBlend < 0.65f || diag.currentOffAxisDegrees > fastExitOffAxis)) {
			// Finish exit fade promptly before the lowering rifle turns sideways and exposes culled outer parts
			transTiming.exitFadeMs = std::min(transTiming.exitFadeMs, 16u);
		}

		const auto adsOut = m_adsTransition.Step(
			dtMs,
			diag.isInADS,
			animGraphSighted,
			softGatesOpen,
			hardAbort,
			transTiming);

		diag.adsPhase = adsOut.phase;
		diag.transitionAlpha = adsOut.smoothAlpha;
		diag.delaySatisfied = adsOut.delaySatisfied;
		diag.scopeActive = adsOut.shouldRenderScope;

		const float minZ = std::max(0.25f, activeCh.optics.minZoom);
		const float maxZ = std::max(minZ, activeCh.optics.maxZoom);
		const bool wheelOwned =
			!UI::ImGuiManager::Get().IsMenuOpen() &&
			stanceEligible &&
			!diag.blockedByBolt &&
			!diag.blockedByGeometricLock &&
			(diag.isInADS || adsOut.shouldRenderScope);
		m_zoomInputOwnsWheel.store(wheelOwned, std::memory_order_relaxed);

		float targetZoom = std::clamp(m_targetZoom.load(std::memory_order_relaxed), minZ, maxZ);
		if (wheelOwned || adsOut.shouldApplyMeshRules || adsOut.shouldRenderScope) {
			const int pendingMilli = m_pendingWheelMilliNotches.exchange(0, std::memory_order_relaxed);
			if (pendingMilli != 0) {
				targetZoom = Foundation::StepLogarithmicMagnification(
					targetZoom,
					static_cast<float>(pendingMilli) * 0.001f,
					minZ,
					maxZ);
			}
		} else {
			m_pendingWheelMilliNotches.store(0, std::memory_order_relaxed);
		}
		m_targetZoom.store(targetZoom, std::memory_order_relaxed);
		if (m_activeChannelIndex < Foundation::ScopeConfig::kMaxChannels) {
			m_channelZoomMemory[m_activeChannelIndex] = targetZoom;
			m_channelZoomInitialized[m_activeChannelIndex] = true;
		}

		// Publish triangle-level sub-mesh culling rules (pre-warms staging cache in hipfire; swaps IB only when aligned in ADS)
		if (ScopedMeshModifier::Get().HasSubmeshCullTargets()) {
			ScopedMeshModifier::Get().BuildSubmeshFilterRequests(
				m_submeshRequests,
				activeCh.meshRules.builtinEyepiece,
				camPos,
				camRight,
				camFwd,
				camUp,
				adsOut.shouldApplyMeshRules,
				hoveredIslandNode,
				hoveredIslandId);
			Rendering::ScopeRenderer::Get().PublishSubmeshFilterRequests(
				Rendering::HookManager::Get().GetDevice(),
				m_submeshRequests);
		} else {
			m_submeshRequests.clear();
			Rendering::ScopeRenderer::Get().ClearSubmeshFilters();
		}

		if (!adsOut.shouldApplyMeshRules) {
			if (!diag.isInADS) {
				WeaponStateTracker::Get().ClearBoltCycling();
				m_zoomThrowLever.SnapToMagnification(targetZoom, minZ, maxZ);
				m_currentZoom.store(targetZoom, std::memory_order_relaxed);
				diag.currentZoom = targetZoom;
			} else {
				const auto preSample = m_zoomThrowLever.Step(targetZoom, minZ, maxZ, dtMs * 0.001f);
				m_currentZoom.store(preSample.smoothedZoom, std::memory_order_relaxed);
				diag.currentZoom = preSample.smoothedZoom;
			}
			m_hasPrevRelDir = false;
			m_smoothedEyeOffsetX = 0.0f;
			m_smoothedEyeOffsetY = 0.0f;
			ScopedMeshModifier::Get().RestoreBaselineState();
			if (anyThermalCapable) {
				ThermalActorTracker::Get().ObserveEquippedOnMainThread(nowSec, maxThermalCooling);
			}
			(void)m_nucController.Evaluate(nowTickMs, false, activeCh.optics.thermalNucShutter);
			Rendering::ScopeRenderer::Get().ClearThermalSnapshot();
			Rendering::ScopeRenderer::Get().ClearFramePacket();
			std::lock_guard lock(m_diagMutex);
			m_diagnostics = diag;
			return;
		}

		// Scope mesh state is ACTIVE (Entering / Active / Exiting).
		ScopedMeshModifier::Get().ApplyScopeActiveState();

		if (!adsOut.shouldRenderScope) {
			if (!diag.isInADS) {
				m_zoomThrowLever.SnapToMagnification(targetZoom, minZ, maxZ);
				m_currentZoom.store(targetZoom, std::memory_order_relaxed);
				diag.currentZoom = targetZoom;
			} else {
				const auto preSample = m_zoomThrowLever.Step(targetZoom, minZ, maxZ, dtMs * 0.001f);
				m_currentZoom.store(preSample.smoothedZoom, std::memory_order_relaxed);
				diag.currentZoom = preSample.smoothedZoom;
			}
			if (anyThermalCapable) {
				ThermalActorTracker::Get().ObserveEquippedOnMainThread(nowSec, maxThermalCooling);
			}
			(void)m_nucController.Evaluate(nowTickMs, false, activeCh.optics.thermalNucShutter);
			Rendering::ScopeRenderer::Get().ClearThermalSnapshot();
			Rendering::ScopeRenderer::Get().ClearFramePacket();
			std::lock_guard lock(m_diagMutex);
			m_diagnostics = diag;
			return;
		}

		const auto zoomSample = m_zoomThrowLever.Step(targetZoom, minZ, maxZ, dtMs * 0.001f);
		const float smoothedZoom = zoomSample.smoothedZoom;
		m_currentZoom.store(smoothedZoom, std::memory_order_relaxed);
		diag.currentZoom = smoothedZoom;

		const auto visionMode = static_cast<ActiveVisionMode>(m_visionMode.load(std::memory_order_relaxed));
		const bool thermalOn = activeCh.optics.thermalCapable && (visionMode == ActiveVisionMode::kThermal);
		const bool nvOn = !thermalOn && activeCh.optics.nightVisionCapable && (visionMode == ActiveVisionMode::kNightVision);
		const int explicitPal = m_thermalExplicitPaletteOverride.load(std::memory_order_relaxed);
		const int effectivePalette = (explicitPal >= 0 && explicitPal < Foundation::OpticsSettings::kThermalPaletteCount)
			? explicitPal
			: ((activeCh.optics.thermalPalette + m_thermalPaletteOffset.load(std::memory_order_relaxed)) %
			   Foundation::OpticsSettings::kThermalPaletteCount);
		diag.nightVisionEnabled = nvOn;
		diag.thermalVisionEnabled = thermalOn;
		diag.activeThermalPalette = effectivePalette;

		const UINT screenW = Rendering::ScopeRenderer::Get().GetLastRenderWidth();
		const UINT screenH = Rendering::ScopeRenderer::Get().GetLastRenderHeight();
		const float fallbackAspect = (screenW > 0 && screenH > 0)
			? (static_cast<float>(screenW) / static_cast<float>(screenH))
			: Foundation::kReferenceAspectRatio;
		const auto fovState = Compat::QueryLiveCameraFovState(pcam, fallbackAspect);
		const float aspect = fovState.liveAspectRatio;
		const float liveFppFov = fovState.firstPersonFovDegrees;
		diag.liveWorldFovDegrees = fovState.worldFovDegrees;
		diag.liveFirstPersonFovDegrees = fovState.firstPersonFovDegrees;

		const auto screenProj = Foundation::ProjectPointToScreenUV(
			camPos, camRight, camFwd, camUp, scopePos, liveFppFov, aspect);

		// Smooth camera-local, frame-rate-independent 3D eyebox parallax sway velocity
		// (Pure rigid camera mouse rotation produces zero delta in camera-local coordinates)
		const Foundation::Vec3 relWorld{
			swayTrackWorld.x - weapCtx.cameraNode->world.translate.x,
			swayTrackWorld.y - weapCtx.cameraNode->world.translate.y,
			swayTrackWorld.z - weapCtx.cameraNode->world.translate.z
		};
		const Foundation::Vec3 relCamLocal{
			Foundation::Dot(relWorld, camRight),
			Foundation::Dot(relWorld, camUp),
			Foundation::Dot(relWorld, camFwd)
		};
		if (m_hasPrevRelDir) {
			const float refFrameFactor = 16.667f / std::max(dtMs, 1.0f);
			const float swayDamp = adsOut.swayVelocityDamping;
			const float rawSwayX = (relCamLocal.x - m_prevRelCamLocal.x) * refFrameFactor * 0.12f * activeCh.optics.parallax.scopeSwayAmount * swayDamp;
			const float rawSwayY = -(relCamLocal.y - m_prevRelCamLocal.y) * refFrameFactor * 0.12f * activeCh.optics.parallax.scopeSwayAmount * swayDamp;
			const float maxTravel = std::max(activeCh.optics.parallax.maxTravel, 0.05f) * 0.08f;
			const float smoothAlpha = 1.0f - std::exp(-dtMs / 68.0f);
			m_smoothedEyeOffsetX = std::clamp(m_smoothedEyeOffsetX + (rawSwayX - m_smoothedEyeOffsetX) * smoothAlpha, -maxTravel, maxTravel);
			m_smoothedEyeOffsetY = std::clamp(m_smoothedEyeOffsetY + (rawSwayY - m_smoothedEyeOffsetY) * smoothAlpha, -maxTravel, maxTravel);
		}
		m_prevRelCamLocal = relCamLocal;
		m_hasPrevRelDir = true;

		// Assemble ScopeFramePacket
		Rendering::ScopeFramePacket pkt{};
		pkt.opticGeneration = m_opticGeneration;
		pkt.active = true;
		pkt.reticlePath = activeCh.optics.reticleTexturePath;
		pkt.liveAnchorNode.reset(anchorNode);
		pkt.targetMagnification = smoothedZoom;
		pkt.tanHalfWorldH = fovState.tanHalfWorldH;
		pkt.userLensRadiusScale = std::clamp(activeCh.optics.lensRadiusUV / 0.19f, 0.25f, 3.0f);

		// Choose render & capture mode
		if (activeCh.meshRules.builtinEyepiece.enabled) {
			pkt.renderMode = Rendering::ScopeRenderMode::kBuiltinHollowEyepiece;
			pkt.captureMode = Rendering::DrawCaptureMode::kNone;
			pkt.builtinShowHousingRing = activeCh.meshRules.builtinEyepiece.showHousingRing;
			pkt.builtinIsRectangular = activeCh.meshRules.builtinEyepiece.isRectangular;
			pkt.builtinInnerRadius = activeCh.meshRules.builtinEyepiece.innerRadius;
			pkt.builtinInnerHeight = activeCh.meshRules.builtinEyepiece.innerHeight;
			pkt.builtinOuterRadius = activeCh.meshRules.builtinEyepiece.outerRadius;
			pkt.builtinTubeDepth = activeCh.meshRules.builtinEyepiece.tubeDepth;
			pkt.builtinLocalOffset = activeCh.meshRules.builtinEyepiece.localOffset;
			pkt.builtinLocalRotation = activeCh.meshRules.builtinEyepiece.localRotation;

			const auto attachNodePtr = ScopedMeshModifier::Get().GetResolvedBuiltinAttachNode();
			auto* attachNode = attachNodePtr ? attachNodePtr.get() : anchorNode;
			pkt.liveBuiltinAttachNode.reset(attachNode);
		} else if (activeCh.optics.legacy2DMode) {
			pkt.renderMode = Rendering::ScopeRenderMode::kLegacy2DFullscreen;
			pkt.captureMode = Rendering::DrawCaptureMode::kNone;
		} else if (carrierShape) {
			pkt.carrierBinding = Compat::ExtractHardwareBinding(carrierShape);
			if (pkt.carrierBinding.Valid()) {
				pkt.renderMode = Rendering::ScopeRenderMode::kWeaponCarrierMesh;
				pkt.captureMode = Rendering::DrawCaptureMode::kDirectHardwareBinding;
			} else {
				pkt.renderMode = Rendering::ScopeRenderMode::kLegacy2DFullscreen;
				pkt.captureMode = Rendering::DrawCaptureMode::kNone;
			}
		} else {
			pkt.renderMode = Rendering::ScopeRenderMode::kWeaponCarrierMesh;
			pkt.captureMode = Rendering::DrawCaptureMode::kLegacyTextureSignature;
		}

		// Populate constant buffer parameters (FOV- & aspect-compensated so target magnification & reticle match across all FPP/World FOVs and screen aspects)
		auto& cb = pkt.shaderConstants;
		cb.scopeCenterUV = {
			std::clamp(screenProj.u, 0.05f, 0.95f),
			std::clamp(screenProj.v, 0.05f, 0.95f)
		};
		const bool isLegacy2DOverlay = (pkt.renderMode == Rendering::ScopeRenderMode::kLegacy2DFullscreen);
		cb.zoom = Foundation::ComputeFovCompensatedShaderZoom(
			smoothedZoom,
			fovState.tanHalfWorldH,
			fovState.tanHalfFppH,
			aspect,
			isLegacy2DOverlay);
		diag.effectiveShaderZoom = cb.zoom;
		cb.reticleScale = std::max(activeCh.optics.reticleSize * 0.25f, 0.05f);
		cb.reticleOffsetUV = {
			activeCh.optics.reticleOffset[0] * 0.001f,
			activeCh.optics.reticleOffset[1] * 0.001f
		};
		cb.camDepth = activeCh.optics.camDepth;
		const bool isLegacyChannel0 = (m_activeChannelIndex == 0) && activeCfg.IsLegacyKeywordPatch();
		if (isLegacyChannel0 && activeCh.optics.parallax.relativeFogRadius > 2.0f) {
			const float normClear = std::clamp(
				(activeCh.optics.parallax.radius / std::max(activeCh.optics.parallax.relativeFogRadius, 0.1f)) * 3.2f,
				0.75f,
				1.60f);
			cb.parallaxRadius = normClear;
			cb.parallaxSoftness = 0.22f;
			cb.parallaxStrength = 1.0f;
			cb.parallaxMaxTravel = std::clamp(activeCh.optics.parallax.maxTravel * 0.2f, 0.5f, 3.0f);
		} else {
			cb.parallaxRadius = std::max(activeCh.optics.parallax.radius, 0.1f);
			cb.parallaxSoftness = std::clamp(activeCh.optics.parallax.relativeFogRadius * 0.05f + 0.12f, 0.03f, 0.85f);
			cb.parallaxStrength = std::clamp(activeCh.optics.parallax.scopeSwayAmount * 0.45f + 0.35f, 0.1f, 4.0f);
			cb.parallaxMaxTravel = activeCh.optics.parallax.maxTravel;
		}
		cb.parallaxRadius = std::max(cb.parallaxRadius * adsOut.eyeboxRadiusScale, 0.08f);
		cb.eyeOffsetUV = { m_smoothedEyeOffsetX, m_smoothedEyeOffsetY };
		cb.transitionAlpha = adsOut.smoothAlpha;
		cb.authoredZoom = smoothedZoom;
		cb.chromaticStrength = activeCh.optics.chromaticStrength;
		cb.distortionStrength = activeCh.optics.sphericalDistortion;
		cb.nvIntensity = activeCh.optics.nvIntensity;
		cb.vignetteStrength = activeCh.optics.vignetteStrength;

		// Compute physical 3D screen-space projected lens radius UV
		const float halfHeightTan = std::max(fovState.tanHalfFppH / std::max(aspect, 0.25f), 0.05f);
		const float fppVertProjScale = Foundation::Compute3DLensVerticalProjectionScale(fovState.tanHalfFppH, aspect);
		const float depthDist = std::max(screenProj.viewDepth, 0.5f);

		if (activeCh.optics.legacy2DMode) {
			const auto legacyRect = Foundation::ComputeLegacy2DRectUV(activeCh.optics, Foundation::kReferenceVerticalHeightPx);
			cb.lensRadiusUV = activeCh.optics.isCircle
				? std::clamp((activeCh.optics.size[0] * 0.5f) / Foundation::kReferenceVerticalHeightPx, 0.04f, 0.75f)
				: std::clamp(std::hypot(legacyRect.widthUV * 0.5f, legacyRect.heightUV * 0.5f), 0.04f, 0.75f);
			cb.scopeOffsetUV = {
				activeCh.optics.positionOffset[0] / Foundation::kReferenceVerticalHeightPx + (!activeCh.optics.isCircle ? legacyRect.centerOffsetX : 0.0f),
				activeCh.optics.positionOffset[1] / Foundation::kReferenceVerticalHeightPx + (!activeCh.optics.isCircle ? legacyRect.centerOffsetY : 0.0f)
			};
			cb.scopeRectUV = {
				legacyRect.centerOffsetX,
				legacyRect.centerOffsetY,
				legacyRect.widthUV,
				legacyRect.heightUV
			};
		} else if (isLegacyChannel0) {
			cb.lensRadiusUV = std::clamp(activeCh.optics.lensRadiusUV * fppVertProjScale, 0.04f, 0.75f);
			cb.scopeOffsetUV = {
				activeCh.optics.positionOffset[0] / 1000.0f,
				activeCh.optics.positionOffset[1] / 1000.0f
			};
			if (activeCh.optics.isCircle) {
				const float localDiam = (activeCh.optics.size[0] > 1.0f)
					? (activeCh.optics.size[0] / 1000.0f)
					: std::max(activeCh.optics.size[0], 0.75f);
				cb.scopeRectUV = { localDiam, 0.0f, 1.0f, 1.0f };
			} else {
				cb.scopeRectUV = {
					activeCh.optics.rectSize[0] / 1000.0f,
					activeCh.optics.rectSize[1] / 1000.0f,
					activeCh.optics.rectSize[2] / 1000.0f,
					activeCh.optics.rectSize[3] / 1000.0f
				};
			}
		} else {
			float resolvedRadiusUV = std::clamp(activeCh.optics.lensRadiusUV * fppVertProjScale, 0.04f, 0.75f);
			if (activeCh.meshRules.builtinEyepiece.enabled) {
				const auto attachNodePtr = ScopedMeshModifier::Get().GetResolvedBuiltinAttachNode();
				const float worldScale = attachNodePtr ? std::max(attachNodePtr->world.scale, 0.01f) : 1.0f;
				const float worldR = activeCh.meshRules.builtinEyepiece.BoundingRadius() * worldScale;
				resolvedRadiusUV = std::clamp(worldR / (2.0f * depthDist * halfHeightTan), 0.04f, 0.75f);
			} else if (carrierShape) {
				RE::NiPoint3 carrierCenter{};
				float carrierRadius = 0.0f;
				Compat::GetTriShapeWorldBound(carrierShape, carrierCenter, carrierRadius);
				if (carrierRadius > 0.05f && screenProj.viewDepth >= 0.5f) {
					const float userRadiusScale = std::clamp(activeCh.optics.lensRadiusUV / 0.19f, 0.25f, 3.0f);
					resolvedRadiusUV = std::clamp(
						(carrierRadius / (2.0f * depthDist * halfHeightTan)) * userRadiusScale,
						0.04f,
						0.75f);
				}
			}
			cb.lensRadiusUV = resolvedRadiusUV;
			cb.scopeOffsetUV = { activeCh.optics.positionOffset[0], activeCh.optics.positionOffset[1] };
			const auto& cPath = activeCh.meshRules.carrierNodePath;
			const bool isStsAimingCarrier =
				std::search(cPath.begin(), cPath.end(), "ScopeAiming", "ScopeAiming" + 11,
					[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }) != cPath.end();
			if (activeCh.optics.isCircle && (isStsAimingCarrier || activeCh.optics.useLocalUvMask)) {
				const float circleDiam = (activeCh.optics.useLocalUvMask && activeCh.optics.rectSize[0] > 0.05f &&
				                          std::abs(activeCh.optics.rectSize[0] - 0.35f) > 1e-3f)
					? activeCh.optics.rectSize[0]
					: 0.73f;
				cb.scopeRectUV = { circleDiam, 0.0f, 1.0f, 1.0f };
			} else {
				cb.scopeRectUV = {
					activeCh.optics.rectSize[0],
					activeCh.optics.rectSize[1],
					activeCh.optics.rectSize[2],
					activeCh.optics.rectSize[3]
				};
			}
		}
		diag.effectiveLensRadiusUV = cb.lensRadiusUV;

		// Apply TTS mechanical throw-lever torque sway & LPVO exit-pupil scaling relative to resolved lensRadiusUV
		{
			const float swayGate = std::clamp(activeCh.optics.parallax.scopeSwayAmount, 0.0f, 1.5f);
			const float maxTravelUV = std::max(activeCh.optics.parallax.maxTravel, 0.05f) * 0.08f;
			const float torqueUV = zoomSample.throwTorqueLensFraction * cb.lensRadiusUV * swayGate;
			const float finalEyeX = std::clamp(m_smoothedEyeOffsetX + torqueUV, -maxTravelUV, maxTravelUV);
			const float finalEyeY = m_smoothedEyeOffsetY;
			cb.eyeOffsetUV = { finalEyeX, finalEyeY };

			const float lateralLensFrac = std::hypot(finalEyeX, finalEyeY) / std::max(cb.lensRadiusUV, 1e-4f);
			const auto eyeboxScale = Foundation::EvaluateZoomEyeboxScaling(zoomSample.zoomRatio, lateralLensFrac);
			cb.parallaxRadius = std::max(cb.parallaxRadius * eyeboxScale.effectivePupilScale, 0.08f);
			cb.parallaxStrength = std::clamp(cb.parallaxStrength * eyeboxScale.parallaxSensitivityScale, 0.1f, 5.0f);
		}

		cb.zMoveFactor = Foundation::ComputeLegacyZMoveFactor(
			scopePos, camPos, activeCh.optics.baseWeaponPos, activeCh.optics.zMovePercentage, activeCh.optics.enableZMove);

		std::uint32_t flags = Rendering::kFlagEnableMerge;
		if (activeCh.optics.isCircle) flags |= Rendering::kFlagIsCircle;
		if (nvOn) flags |= Rendering::kFlagEnableNV;
		if (activeCh.optics.scaleReticleWithZoom) flags |= Rendering::kFlagScaleReticleZoom;
		if (activeCh.optics.chromaticAberration) flags |= Rendering::kFlagChromaticAberration;
		const auto& cPathForFlag = activeCh.meshRules.carrierNodePath;
		const bool isStsCarrierForFlag =
			std::search(cPathForFlag.begin(), cPathForFlag.end(), "ScopeAiming", "ScopeAiming" + 11,
				[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }) != cPathForFlag.end();
		if ((activeCh.optics.useLocalUvMask || isStsCarrierForFlag || isLegacyChannel0) &&
			!activeCh.optics.legacy2DMode &&
			!activeCh.meshRules.builtinEyepiece.enabled) {
			flags |= Rendering::kFlagUseLocalUvMask;
		}
		if (activeCh.optics.enableZMove) flags |= Rendering::kFlagEnableZMove;

		if (thermalOn) {
			flags |= Rendering::kFlagEnableThermal;
			if (m_pendingNucTrigger.exchange(false, std::memory_order_relaxed)) {
				m_nucController.Trigger(nowTickMs);
			}
			const auto nucSnap = m_nucController.Evaluate(nowTickMs, true, activeCh.optics.thermalNucShutter);
			if (nucSnap.progress > 0.001f) {
				flags |= Rendering::kFlagThermalNucActive;
			}
			if (nucSnap.shutterClosed) {
				flags |= Rendering::kFlagThermalNucFrozen;
			}

			const float halfConeDeg = std::clamp(std::max(fovState.worldFovDegrees * 0.75f, 55.0f), 45.0f, 82.0f);
			const float cosHalfCone = std::cos(halfConeDeg * (std::numbers::pi_v<float> / 180.0f));

			// Compute true world-space camera origin & forward for world-space actor frustum culling
			// (1st-person camPos lives in Move1stPersonToOrigin space near (0,0,0), not world space).
			Foundation::Vec3 worldCamPos = camPos;
			Foundation::Vec3 worldCamFwd = camFwd;
			if (const auto* thermalPlayer = RE::PlayerCharacter::GetSingleton()) {
				const auto p = thermalPlayer->GetPosition();
				const Foundation::Vec3 playerEye{ p.x, p.y, p.z + 64.0f };
				worldCamPos = playerEye;
				if (const auto* worldCam = RE::Main::WorldRootCamera()) {
					const Foundation::Vec3 wcPos{
						worldCam->world.translate.x,
						worldCam->world.translate.y,
						worldCam->world.translate.z
					};
					const Foundation::Vec3 diff = wcPos - playerEye;
					if (std::isfinite(wcPos.x + wcPos.y + wcPos.z) && Foundation::Dot(diff, diff) <= (512.0f * 512.0f)) {
						worldCamPos = wcPos;
					}
					const auto& r = worldCam->world.rotate;
					const Foundation::Vec3 wcFwd{ r.entry[0][0], r.entry[0][1], r.entry[0][2] };
					if (std::isfinite(wcFwd.x + wcFwd.y + wcFwd.z) && Foundation::Dot(wcFwd, wcFwd) > 1e-4f) {
						worldCamFwd = Foundation::Normalize(wcFwd);
					}
				}
			} else if (const auto* worldCam = RE::Main::WorldRootCamera()) {
				worldCamPos = {
					worldCam->world.translate.x,
					worldCam->world.translate.y,
					worldCam->world.translate.z
				};
			}

			auto thermalSnap = ThermalActorTracker::Get().UpdateActiveOnMainThread(
				nowSec,
				activeCh.optics.thermalCoolingSeconds,
				worldCamPos,
				worldCamFwd,
				cosHalfCone);

			cb.thermalColdPivot = 0.27f;
			cb.thermalOutlineStrength = std::clamp(activeCh.optics.thermalOutlineStrength, 0.0f, 1.0f);
			cb.thermalTime = static_cast<float>(std::fmod(nowSec, 10000.0));
			cb.thermalDrift = nucSnap.driftWeight;
			cb.thermalContrast = std::clamp(activeCh.optics.thermalContrast, 0.50f, 2.50f);
			cb.thermalNoise = std::clamp(activeCh.optics.thermalNoise, 0.0f, 0.15f);
			cb.thermalHalo = std::clamp(activeCh.optics.thermalHalo, 0.0f, 1.0f);
			cb.thermalSharpness = std::clamp(activeCh.optics.thermalSharpness, 0.0f, 1.0f);
			cb.thermalPalette = static_cast<std::uint32_t>(effectivePalette);
			cb.thermalSensorGrid = static_cast<std::uint32_t>(
				std::clamp(activeCh.optics.thermalSensorGrid, 0, Foundation::OpticsSettings::kThermalSensorGridCount - 1));
			cb.thermalNucProgress = nucSnap.progress;
			if (thermalSnap) {
				cb.thermalSunDirWeight = {
					thermalSnap->sunDirWeight[0],
					thermalSnap->sunDirWeight[1],
					thermalSnap->sunDirWeight[2],
					thermalSnap->sunDirWeight[3]
				};
				cb.thermalAtmExtinction = thermalSnap->atmExtinctionScale;
			} else {
				cb.thermalSunDirWeight = { 0.0f, 0.0f, 1.0f, 0.0f };
				cb.thermalAtmExtinction = 1.0f;
			}
			Rendering::ScopeRenderer::Get().PublishThermalSnapshot(std::move(thermalSnap), nucSnap.shutterClosed);
		} else {
			if (anyThermalCapable) {
				ThermalActorTracker::Get().ObserveEquippedOnMainThread(nowSec, maxThermalCooling);
			}
			(void)m_nucController.Evaluate(nowTickMs, false, activeCh.optics.thermalNucShutter);
			Rendering::ScopeRenderer::Get().ClearThermalSnapshot();
		}

		cb.flags = flags;
		cb.mode = static_cast<std::uint32_t>(pkt.renderMode);

		Rendering::ScopeRenderer::Get().PublishFramePacket(pkt);

		std::lock_guard lock(m_diagMutex);
		m_diagnostics = diag;
	}
}
