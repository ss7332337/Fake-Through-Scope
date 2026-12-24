#include "foundation/ScopeCoexistenceAbi.h"
#include "gameplay/ScopeRepository.h"
#include "gameplay/ScopeStanceMachine.h"
#include "gameplay/WeaponStateTracker.h"
#include "gameplay/ZoomDataController.h"
#include "rendering/HookManager.h"
#include "rendering/ScopeRenderer.h"
#include "ui/ImGuiManager.h"

#include <algorithm>
#include <vector>

namespace
{
	bool ParseMatchQuery(
		const ScopeCoexistence::ScopeWeaponMatchQuery* query,
		FTS::Foundation::FormIdentity& outWeapon,
		std::vector<FTS::Foundation::FormIdentity>& outMods) noexcept
	{
		if (!query ||
			query->structSize < sizeof(ScopeCoexistence::ScopeWeaponMatchQuery) ||
			query->abiVersion != ScopeCoexistence::kAbiVersion ||
			!query->weaponModName ||
			query->weaponModName[0] == '\0' ||
			query->weaponLocalFormID == 0) {
			return false;
		}
		if (query->attachedModCount > 0 && !query->attachedMods) {
			return false;
		}
		if (query->attachedModCount > 256u) {
			return false;
		}
		outWeapon = { query->weaponLocalFormID, query->weaponModName };
		if (!outWeapon.Valid()) {
			return false;
		}
		outMods.clear();
		outMods.reserve(query->attachedModCount);
		for (std::uint32_t i = 0; i < query->attachedModCount; ++i) {
			const auto& pair = query->attachedMods[i];
			if (!pair.modFileName || pair.modFileName[0] == '\0' || pair.localFormID == 0) {
				continue;
			}
			FTS::Foundation::FormIdentity modId{ pair.localFormID, pair.modFileName };
			if (modId.Valid()) {
				outMods.push_back(std::move(modId));
			}
		}
		return true;
	}
}

extern "C" __declspec(dllexport) bool __cdecl FTS_QueryCoexistenceState(
	ScopeCoexistence::FtsCoexistenceSnapshot* out) noexcept
{
	if (!out ||
		out->structSize < sizeof(ScopeCoexistence::FtsCoexistenceSnapshot) ||
		out->abiVersion != ScopeCoexistence::kAbiVersion) {
		return false;
	}
	try {
		const auto diag = FTS::Gameplay::ScopeStanceMachine::Get().GetDiagnostics();
		const auto ctx = FTS::Gameplay::WeaponStateTracker::Get().GetSnapshot();
		out->structSize = sizeof(ScopeCoexistence::FtsCoexistenceSnapshot);
		out->abiVersion = ScopeCoexistence::kAbiVersion;
		out->runtimeReady = FTS::Rendering::HookManager::Get().AreD3DHooksInstalled() ? 1u : 0u;
		out->workbenchMenuOpen = FTS::UI::ImGuiManager::Get().IsMenuOpen() ? 1u : 0u;
		out->ownsCurrentWeapon = diag.hasConfig ? 1u : 0u;
		out->scopeActive = diag.scopeActive ? 1u : 0u;
		out->drawInterceptActive = FTS::Rendering::ScopeRenderer::Get().ShouldInterceptDrawIndexed() ? 1u : 0u;
		out->reserved[0] = 0u;
		out->reserved[1] = 0u;
		out->reserved[2] = 0u;
		out->ownedInstancePtr = diag.hasConfig ? reinterpret_cast<std::uintptr_t>(ctx.instanceData) : 0u;
		out->syntheticZoomFormPtr = FTS::Gameplay::ZoomDataController::Get().GetSyntheticZoomFormAddress();
		return true;
	} catch (...) {
		return false;
	}
}

extern "C" __declspec(dllexport) bool __cdecl FTS_ShouldOverrideTtsForWeapon(
	const ScopeCoexistence::ScopeWeaponMatchQuery* query) noexcept
{
	try {
		FTS::Foundation::FormIdentity weapon{};
		std::vector<FTS::Foundation::FormIdentity> mods;
		if (!ParseMatchQuery(query, weapon, mods)) {
			return false;
		}

		const auto tracked = FTS::Gameplay::WeaponStateTracker::Get().GetSnapshot();
		const bool queryMatchesTracked = tracked.hasGun && tracked.weaponIdentity == weapon && tracked.attachedModIds == mods;
		const auto& trackedCfg = tracked.matchedConfig ? tracked.matchedConfig : tracked.shadowedByTtsConfig;

		// Check active live authoring draft first so toggling "Override TTS" in F6 switches ownership live.
		if (const auto draft = FTS::Gameplay::ScopeStanceMachine::Get().GetAuthoringDraftSnapshot()) {
			if (draft->IsModernEspFree()) {
				const bool targetMatch =
					(draft->targetForm == weapon) ||
					(std::find(mods.begin(), mods.end(), draft->targetForm) != mods.end());
				const bool variantMatch = draft->match.Empty() || draft->match.Matches(weapon, mods);
				if (targetMatch && variantMatch) {
					return draft->overrideTts;
				}
			} else if (queryMatchesTracked && trackedCfg && draft->ConfigKey() == trackedCfg->ConfigKey()) {
				return draft->overrideTts;
			}
		}

		if (FTS::Gameplay::ScopeRepository::Get().ShouldOverrideTtsForWeapon(weapon, mods)) {
			return true;
		}
		if (queryMatchesTracked && trackedCfg && !trackedCfg->IsModernEspFree()) {
			return trackedCfg->overrideTts;
		}
		return false;
	} catch (...) {
		return false;
	}
}

extern "C" __declspec(dllexport) const void* __cdecl FTS_ResolvePassthroughDrawIndexedCaller(
	const void* returnSite) noexcept
{
	return FTS::Rendering::HookManager::ResolvePassthroughDrawIndexedCaller(returnSite);
}
