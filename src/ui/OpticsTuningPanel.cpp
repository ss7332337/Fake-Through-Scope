#include "ui/ImGuiManager.h"
#include "gameplay/ScopeRepository.h"
#include "gameplay/ScopeStanceMachine.h"
#include "gameplay/ThermalActorTracker.h"
#include "rendering/HookManager.h"
#include "rendering/ScopeRenderer.h"
#include "ui/LocalizationManager.h"
#include "ui/UiHelpers.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace FTS::UI
{
	using Detail::CaseInsensitiveContains;
	using Detail::HelpMarker;
	using Detail::MakeFixedLabel;
	using Detail::VirtualKeyLabel;

	void ImGuiManager::DrawOpticsAndVisionTab(const Gameplay::EquippedWeaponContext& ctx)
	{
		if (!ctx.hasGun || !m_hasActiveDraft) {
			ImGui::TextDisabled("%s", LOC("empty.need_patch"));
			return;
		}

		auto ch = GetEditingChannel();
		bool changed = false;

		// 1. Magnification & Reticle
		if (ImGui::CollapsingHeader(MakeFixedLabel("optics.mag_header", "hdr_mag").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			ImGui::PushItemWidth(-185.0f);
			changed |= ImGui::SliderFloat(LOC("optics.min_zoom"), &ch.optics.minZoom, 1.0f, 20.0f, "%.2fx");
			changed |= ImGui::SliderFloat(LOC("optics.max_zoom"), &ch.optics.maxZoom, ch.optics.minZoom, 25.0f, "%.2fx");
			changed |= ImGui::SliderFloat(LOC("optics.init_zoom"), &ch.optics.initialZoom, ch.optics.minZoom, ch.optics.maxZoom, "%.2fx");
			ImGui::PopItemWidth();

			changed |= ImGui::Checkbox(LOC("optics.ffp"), &ch.optics.scaleReticleWithZoom);
			HelpMarker("optics.ffp.tip");

			ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - 210.0f));
			if (ImGui::InputTextWithHint(
					MakeFixedLabel("optics.reticle_tex", "reticle_tex").c_str(),
					LOC("optics.reticle_hint"),
					&ch.optics.reticleTexturePath)) {
				Rendering::ScopeRenderer::Get().InvalidateReticleCache();
				changed = true;
			}
			if (!m_cachedReticleFiles.empty()) {
				ImGui::SameLine();
				if (ImGui::BeginCombo("##retpicker", LOC("optics.reticle_browse"), ImGuiComboFlags_NoPreview)) {
					ImGui::SetNextItemWidth(220.0f);
					ImGui::InputTextWithHint("##retfilter", LOC("optics.reticle_filter"), &m_reticleSearchFilter);
					ImGui::Separator();
					if (ImGui::Selectable(LOC("optics.reticle_builtin"), ch.optics.reticleTexturePath.empty())) {
						ch.optics.reticleTexturePath.clear();
						changed = true;
					}
					for (const auto& f : m_cachedReticleFiles) {
						if (!CaseInsensitiveContains(f, m_reticleSearchFilter)) {
							continue;
						}
						if (ImGui::Selectable(f.c_str(), ch.optics.reticleTexturePath == f)) {
							ch.optics.reticleTexturePath = f;
							Rendering::ScopeRenderer::Get().InvalidateReticleCache();
							changed = true;
						}
					}
					ImGui::EndCombo();
				}
			}

			ImGui::PushItemWidth(-185.0f);
			changed |= ImGui::SliderFloat(LOC("optics.reticle_scale"), &ch.optics.reticleSize, 0.25f, 32.0f, "%.2f");
			changed |= ImGui::DragFloat2(LOC("optics.reticle_offset"), ch.optics.reticleOffset.data(), 0.25f, -300.0f, 300.0f, "%.2f");
			ImGui::PopItemWidth();
		}

		// 2. Eyebox, Parallax & Lens Optics
		if (ImGui::CollapsingHeader(MakeFixedLabel("optics.parallax_header", "hdr_parallax").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			ImGui::PushItemWidth(-185.0f);
			changed |= ImGui::SliderFloat(LOC("optics.lens_radius_uv"), &ch.optics.lensRadiusUV, 0.05f, 0.50f, "%.3f");
			HelpMarker("optics.lens_radius_uv.tip");
			changed |= ImGui::SliderFloat(LOC("optics.exit_pupil"), &ch.optics.parallax.radius, 0.20f, 3.0f, "%.2f");
			HelpMarker("optics.exit_pupil.tip");
			changed |= ImGui::SliderFloat(LOC("optics.edge_softness"), &ch.optics.parallax.relativeFogRadius, 0.05f, 5.0f, "%.2f");
			HelpMarker("optics.edge_softness.tip");
			changed |= ImGui::SliderFloat(LOC("optics.sway"), &ch.optics.parallax.scopeSwayAmount, 0.0f, 6.0f, "%.2f");
			HelpMarker("optics.sway.tip");
			changed |= ImGui::SliderFloat(LOC("optics.max_travel"), &ch.optics.parallax.maxTravel, 0.1f, 6.0f, "%.2f");
			changed |= ImGui::SliderFloat(LOC("optics.vignette"), &ch.optics.vignetteStrength, 0.0f, 1.0f, "%.2f");
			changed |= ImGui::SliderFloat(LOC("optics.distortion"), &ch.optics.sphericalDistortion, -1.5f, 1.5f, "%.3f");
			HelpMarker("optics.distortion.tip");
			ImGui::PopItemWidth();

			changed |= ImGui::Checkbox(LOC("optics.ca_enable"), &ch.optics.chromaticAberration);
			if (ch.optics.chromaticAberration) {
				ImGui::PushItemWidth(-185.0f);
				changed |= ImGui::SliderFloat(LOC("optics.ca_strength"), &ch.optics.chromaticStrength, 0.0f, 0.025f, "%.4f");
				ImGui::PopItemWidth();
			}
		}

		// 3. Night Vision & Thermal Imaging (clean dedicated section, separated from timing & legacy 2D)
		if (ImGui::CollapsingHeader(MakeFixedLabel("optics.vision_header", "hdr_vision_modes").c_str())) {
			changed |= ImGui::Checkbox(LOC("optics.nv_enable"), &ch.optics.nightVisionCapable);
			if (ch.optics.nightVisionCapable) {
				ImGui::PushItemWidth(-185.0f);
				changed |= ImGui::SliderFloat(LOC("optics.nv_gain"), &ch.optics.nvIntensity, 0.5f, 8.0f, "%.2f");
				ImGui::PopItemWidth();
			}

			ImGui::Separator();
			changed |= ImGui::Checkbox(LOC("optics.thermal_enable"), &ch.optics.thermalCapable);
			HelpMarker("optics.thermal_enable.tip");
			if (ch.optics.thermalCapable) {
				changed |= ImGui::Checkbox(LOC("optics.thermal_default_on"), &ch.optics.thermalDefaultOn);

				ImGui::PushItemWidth(-185.0f);
				const char* paletteLabels[Foundation::OpticsSettings::kThermalPaletteCount] = {
					LOC("optics.thermal_palette.white_hot"),
					LOC("optics.thermal_palette.black_hot"),
					LOC("optics.thermal_palette.ironbow"),
					LOC("optics.thermal_palette.green_phosphor"),
					LOC("optics.thermal_palette.arctic_predator")
				};
				const int palIdx = std::clamp(ch.optics.thermalPalette, 0, Foundation::OpticsSettings::kThermalPaletteCount - 1);
				if (ImGui::BeginCombo(MakeFixedLabel("optics.thermal_palette", "combo_th_pal").c_str(), paletteLabels[palIdx])) {
					for (int i = 0; i < Foundation::OpticsSettings::kThermalPaletteCount; ++i) {
						if (ImGui::Selectable(paletteLabels[i], palIdx == i)) {
							ch.optics.thermalPalette = i;
							changed = true;
						}
					}
					ImGui::EndCombo();
				}

				const char* gridLabels[3] = {
					LOC("optics.thermal_grid.native"),
					LOC("optics.thermal_grid.640"),
					LOC("optics.thermal_grid.320")
				};
				const int gridIdx = std::clamp(ch.optics.thermalSensorGrid, 0, 2);
				if (ImGui::BeginCombo(MakeFixedLabel("optics.thermal_grid", "combo_th_grid").c_str(), gridLabels[gridIdx])) {
					for (int i = 0; i < 3; ++i) {
						if (ImGui::Selectable(gridLabels[i], gridIdx == i)) {
							ch.optics.thermalSensorGrid = i;
							changed = true;
						}
					}
					ImGui::EndCombo();
				}

				changed |= ImGui::SliderFloat(LOC("optics.thermal_contrast"), &ch.optics.thermalContrast, 0.50f, 2.50f, "%.2f");
				changed |= ImGui::SliderFloat(LOC("optics.thermal_noise"), &ch.optics.thermalNoise, 0.0f, 0.15f, "%.3f");
				changed |= ImGui::SliderFloat(LOC("optics.thermal_halo"), &ch.optics.thermalHalo, 0.0f, 1.0f, "%.2f");
				changed |= ImGui::SliderFloat(LOC("optics.thermal_sharpness"), &ch.optics.thermalSharpness, 0.0f, 1.0f, "%.2f");
				changed |= ImGui::SliderFloat(LOC("optics.thermal_cooling"), &ch.optics.thermalCoolingSeconds, 5.0f, 180.0f, "%.0f s");
				changed |= ImGui::SliderFloat(LOC("optics.thermal_outline"), &ch.optics.thermalOutlineStrength, 0.0f, 1.0f, "%.2f");
				HelpMarker("optics.thermal_outline.tip");
				ImGui::PopItemWidth();

				changed |= ImGui::Checkbox(LOC("optics.thermal_nuc"), &ch.optics.thermalNucShutter);
				HelpMarker("optics.thermal_nuc.tip");

				const bool thActiveNow = Gameplay::ScopeStanceMachine::Get().IsThermalVisionActive();
				if (ImGui::SmallButton(thActiveNow ? LOC("optics.thermal_preview_off") : LOC("optics.thermal_preview_on"))) {
					Gameplay::ScopeStanceMachine::Get().SetThermalVisionActive(!thActiveNow, ch.optics.thermalPalette);
				}
				ImGui::SameLine();
				ImGui::TextDisabled(
					"%s",
					LocalizationManager::Get().TrFormat(
						"optics.thermal_live_status",
						std::to_string(Gameplay::ThermalActorTracker::Get().GetTrackedMeshCount()),
						std::to_string(Rendering::ScopeRenderer::Get().GetThermalLastFrameDraws())).c_str());
			}
		}

		// 4. ADS Transition Timing (dedicated section)
		if (ImGui::CollapsingHeader(MakeFixedLabel("optics.timing_header", "hdr_ads_timing").c_str())) {
			ImGui::PushItemWidth(-185.0f);
			int delayMs = static_cast<int>(ch.optics.enterDelayMs);
			if (ImGui::SliderInt(LOC("optics.enter_delay"), &delayMs, 0, 1000, "%d ms")) {
				ch.optics.enterDelayMs = static_cast<std::uint32_t>(std::max(0, delayMs));
				changed = true;
			}
			HelpMarker("optics.enter_delay.tip");
			int enterFadeMs = static_cast<int>(ch.optics.enterFadeMs);
			if (ImGui::SliderInt(LOC("optics.enter_fade"), &enterFadeMs, 0, 400, "%d ms")) {
				ch.optics.enterFadeMs = static_cast<std::uint32_t>(std::max(0, enterFadeMs));
				changed = true;
			}
			int exitFadeMs = static_cast<int>(ch.optics.exitFadeMs);
			if (ImGui::SliderInt(LOC("optics.exit_fade"), &exitFadeMs, 0, 400, "%d ms")) {
				ch.optics.exitFadeMs = static_cast<std::uint32_t>(std::max(0, exitFadeMs));
				changed = true;
			}
			ImGui::PopItemWidth();
			changed |= ImGui::Checkbox(LOC("optics.bolt_pause"), &ch.optics.disableDuringBolt);
		}

		if (changed) {
			ch.optics.maxZoom = std::max(ch.optics.minZoom, ch.optics.maxZoom);
			ch.optics.initialZoom = std::clamp(ch.optics.initialZoom, ch.optics.minZoom, ch.optics.maxZoom);
			PublishLiveDraft();
		}
	}

	void ImGuiManager::DrawStanceAndMatchTab(const Gameplay::EquippedWeaponContext& ctx)
	{
		if (!ctx.hasGun || !m_hasActiveDraft) {
			ImGui::TextDisabled("%s", LOC("empty.need_patch"));
			return;
		}

		auto ch = GetEditingChannel();
		const auto diag = Gameplay::ScopeStanceMachine::Get().GetDiagnostics();

		// 1. 3D Side-Aim Safety Lock & Eyebox Gate
		if (ImGui::CollapsingHeader(MakeFixedLabel("stance.geo_header", "hdr_geo_lock").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			bool chChanged = false;
			chChanged |= ImGui::Checkbox(LOC("stance.geo_enable"), &ch.stanceRules.enableGeometricSafetyLock);
			HelpMarker("stance.geo_enable.tip");

			const std::string liveAngles = LocalizationManager::Get().TrFormat(
				"stance.live_status",
				std::format("{:.1f}", diag.currentSignedRollDegrees),
				std::format("{:.1f}", diag.currentOffAxisDegrees));
			ImGui::TextUnformatted(liveAngles.c_str());
			ImGui::SameLine();
			if (ch.stanceRules.enableGeometricSafetyLock) {
				if (diag.blockedByGeometricLock) {
					ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.25f, 1.0f), "[%s]", LOC("stance.state_blocked"));
				} else {
					ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.50f, 1.0f), "[%s]", LOC("stance.state_aligned"));
				}
			} else {
				ImGui::TextDisabled("[OFF]");
			}
			if (ch.stanceRules.enableGeometricSafetyLock && ch.stanceRules.useEyeboxCylinderGate && !ch.optics.legacy2DMode) {
				ImGui::TextDisabled("d=%.2f / enter<=%.2f / exit<=%.2f | dRoll=%.1f°",
					diag.currentRadialMissUnits, diag.currentEyeboxEnterUnits, diag.currentEyeboxExitUnits, diag.currentDeltaRollDegrees);
			}

			ImGui::BeginDisabled(!ch.stanceRules.enableGeometricSafetyLock);
			ImGui::SetNextItemWidth(std::max(160.0f, ImGui::GetContentRegionAvail().x - 250.0f));
			chChanged |= ImGui::SliderFloat(LOC("stance.base_roll"), &ch.stanceRules.baselineRollDegrees, -75.0f, 75.0f, "%.1f°");
			ImGui::SameLine();
			if (ImGui::SmallButton(LOC("stance.capture_roll"))) {
				ch.stanceRules.baselineRollDegrees = std::clamp(std::round(diag.currentSignedRollDegrees * 10.0f) * 0.1f, -75.0f, 75.0f);
				chChanged = true;
			}
			if (std::abs(ch.stanceRules.baselineRollDegrees) > 0.05f) {
				ImGui::SameLine();
				if (ImGui::SmallButton("0°")) {
					ch.stanceRules.baselineRollDegrees = 0.0f;
					chChanged = true;
				}
			}

			ImGui::PushItemWidth(-185.0f);
			chChanged |= ImGui::SliderFloat(LOC("stance.max_roll"), &ch.stanceRules.maxRollDegrees, 8.0f, 75.0f, "%.1f°");
			ImGui::PopItemWidth();

			chChanged |= ImGui::Checkbox(LOC("stance.eyebox_gate"), &ch.stanceRules.useEyeboxCylinderGate);
			HelpMarker("stance.eyebox_gate.tip");
			ImGui::PushItemWidth(-185.0f);
			if (ch.stanceRules.useEyeboxCylinderGate && !ch.optics.legacy2DMode) {
				chChanged |= ImGui::SliderFloat(LOC("stance.eyebox_scale"), &ch.stanceRules.eyeboxSelectionScale, 0.60f, 3.00f, "%.2fx");
			} else {
				chChanged |= ImGui::SliderFloat(LOC("stance.max_offaxis"), &ch.stanceRules.maxOffAxisDegrees, 5.0f, 60.0f, "%.1f°");
			}
			ImGui::PopItemWidth();
			ImGui::EndDisabled();
			if (chChanged) PublishLiveDraft();
		}

		// 2. Patch Matching Scope (DefaultOpen so users don't miss weapon/riser variant rules)
		if (m_draft.IsModernEspFree() &&
			ImGui::CollapsingHeader(MakeFixedLabel("variant.header", "hdr_variant_match").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			bool restrictWeap = m_draft.match.weapon.Valid();
			if (ImGui::Checkbox(LOC("variant.restrict_weapon"), &restrictWeap)) {
				if (restrictWeap) {
					m_draft.match.weapon = ctx.weaponIdentity;
				} else {
					m_draft.match.weapon = {};
					m_draft.match.requiredMods.clear();
				}
				PublishLiveDraft();
			}
			HelpMarker("variant.restrict_weapon.tip");

			if (m_draft.match.weapon.Valid() && !ctx.attachedMods.empty()) {
				ImGui::TextDisabled("%s", LOC("variant.req_mods_hint"));
				for (std::size_t idx = 0; idx < ctx.attachedMods.size(); ++idx) {
					const auto& modInfo = ctx.attachedMods[idx];
					if (modInfo.identity == m_draft.targetForm) {
						continue;
					}
					auto it = std::find(
						m_draft.match.requiredMods.begin(),
						m_draft.match.requiredMods.end(),
						modInfo.identity);
					bool required = (it != m_draft.match.requiredMods.end());
					ImGui::PushID(static_cast<int>(idx + 4000));
					const std::string modLabel = std::format("{} [{}]", modInfo.fullName, modInfo.identity.Key());
					if (ImGui::Checkbox(modLabel.c_str(), &required)) {
						if (required) {
							m_draft.match.requiredMods.push_back(modInfo.identity);
						} else if (it != m_draft.match.requiredMods.end()) {
							m_draft.match.requiredMods.erase(it);
						}
						PublishLiveDraft();
					}
					ImGui::PopID();
				}
			}
		}

		// 3. Advanced Keyword & Animation Graph Rules (collapsed by default)
		if (ImGui::CollapsingHeader(MakeFixedLabel("stance.kw_header", "hdr_kw_rules").c_str())) {
			bool chChanged = false;
			ImGui::PushItemWidth(-185.0f);
			chChanged |= ImGui::InputTextWithHint(
				MakeFixedLabel("stance.req_kw", "req_kw").c_str(),
				LOC("stance.req_kw_hint"),
				&ch.stanceRules.requireAnimFlavorKeyword);
			chChanged |= ImGui::InputTextWithHint(
				MakeFixedLabel("stance.req_anim_var", "req_anim_var").c_str(),
				LOC("stance.req_anim_var_hint"),
				&ch.stanceRules.requireAnimGraphBoolVar);
			ImGui::PopItemWidth();
			if (!ch.stanceRules.requireAnimGraphBoolVar.empty()) {
				chChanged |= ImGui::Checkbox(LOC("stance.expected_true"), &ch.stanceRules.requireAnimGraphBoolValue);
			}

			ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - 100.0f));
			ImGui::InputTextWithHint("##forbidkw", LOC("stance.forbid_kw_hint"), &m_newForbidKeywordInput);
			ImGui::SameLine();
			if (ImGui::Button(LOC("stance.forbid_add")) && !m_newForbidKeywordInput.empty()) {
				ch.stanceRules.forbidPlayerKeywords.push_back(m_newForbidKeywordInput);
				m_newForbidKeywordInput.clear();
				chChanged = true;
			}
			for (std::size_t i = 0; i < ch.stanceRules.forbidPlayerKeywords.size();) {
				ImGui::BulletText("%s", ch.stanceRules.forbidPlayerKeywords[i].c_str());
				ImGui::SameLine();
				ImGui::PushID(static_cast<int>(i + 2000));
				if (ImGui::SmallButton("X")) {
					ch.stanceRules.forbidPlayerKeywords.erase(
						ch.stanceRules.forbidPlayerKeywords.begin() + static_cast<std::ptrdiff_t>(i));
					chChanged = true;
					ImGui::PopID();
					continue;
				}
				ImGui::PopID();
				++i;
			}
			if (chChanged) PublishLiveDraft();
		}
	}

	void ImGuiManager::DrawGlobalSettingsTab()
	{
		auto globalCfg = Gameplay::ScopeRepository::Get().GetGlobalConfig();
		const auto originalLanguage = globalCfg.language;
		bool globalChanged = false;

		if (ImGui::CollapsingHeader(MakeFixedLabel("settings.general_header", "hdr_global_general").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			const auto& locMgr = LocalizationManager::Get();
			const std::string sysLangCode = locMgr.GetDetectedSystemLanguage();
			const auto* sysDesc = Foundation::FindLanguageDescriptor(sysLangCode);
			const std::string sysNativeName = sysDesc ? std::string(sysDesc->nativeName) : sysLangCode;
			const std::string autoLabel = locMgr.TrFormat("settings.lang_auto", sysNativeName);

			const bool isAuto = Foundation::IsAutoLanguageSetting(globalCfg.language);
			std::string currentPreview = autoLabel;
			if (!isAuto) {
				if (const auto* activeDesc = Foundation::FindLanguageDescriptor(locMgr.GetEffectiveLanguage())) {
					currentPreview = std::format("{} ({})", activeDesc->nativeName, activeDesc->code);
				}
			}

			ImGui::PushItemWidth(-200.0f);
			if (ImGui::BeginCombo(MakeFixedLabel("settings.language", "combo_lang").c_str(), currentPreview.c_str())) {
				if (ImGui::Selectable(autoLabel.c_str(), isAuto)) {
					globalCfg.language = std::string(Foundation::kAutoLanguageCode);
					globalChanged = true;
				}
				ImGui::Separator();
				for (const auto& lang : Foundation::kSupportedLanguages) {
					const bool selected = !isAuto && (locMgr.GetEffectiveLanguage() == lang.code);
					const std::string itemLabel = std::format("{} ({})", lang.nativeName, lang.code);
					if (ImGui::Selectable(itemLabel.c_str(), selected)) {
						globalCfg.language = std::string(lang.code);
						globalChanged = true;
					}
				}
				ImGui::EndCombo();
			}

			if (m_fontMissingGlyphs) {
				ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.28f, 1.0f), "%s", LOC("settings.font_warning"));
			}

			constexpr int menuKeys[] = { VK_F5, VK_F6, VK_F7, VK_F8, VK_F9, VK_F10, VK_F11, VK_INSERT, VK_HOME, VK_END };
			if (ImGui::BeginCombo(MakeFixedLabel("settings.menu_key", "combo_menu_key").c_str(), VirtualKeyLabel(globalCfg.guiKey))) {
				for (int k : menuKeys) {
					if (ImGui::Selectable(VirtualKeyLabel(k), globalCfg.guiKey == k)) {
						globalCfg.guiKey = k;
						globalChanged = true;
					}
				}
				ImGui::EndCombo();
			}

			constexpr int modKeys[] = { -1, 160, 162, 164 };
			if (ImGui::BeginCombo(MakeFixedLabel("settings.nv_mod_key", "combo_nv_mod").c_str(), VirtualKeyLabel(globalCfg.comboNVKey))) {
				for (int k : modKeys) {
					if (ImGui::Selectable(VirtualKeyLabel(k), globalCfg.comboNVKey == k)) {
						globalCfg.comboNVKey = k;
						globalChanged = true;
					}
				}
				ImGui::EndCombo();
			}

			if (ImGui::BeginCombo(MakeFixedLabel("settings.nv_key", "combo_nv_key").c_str(), VirtualKeyLabel(globalCfg.nvKey))) {
				for (int k = 'A'; k <= 'Z'; ++k) {
					if (ImGui::Selectable(VirtualKeyLabel(k), globalCfg.nvKey == k)) {
						globalCfg.nvKey = k;
						globalChanged = true;
					}
				}
				ImGui::EndCombo();
			}

			if (ImGui::BeginCombo(MakeFixedLabel("settings.thermal_pal_mod_key", "combo_th_pal_mod").c_str(), VirtualKeyLabel(globalCfg.comboThermalPaletteKey))) {
				for (int k : modKeys) {
					if (ImGui::Selectable(VirtualKeyLabel(k), globalCfg.comboThermalPaletteKey == k)) {
						globalCfg.comboThermalPaletteKey = k;
						globalChanged = true;
					}
				}
				ImGui::EndCombo();
			}

			if (ImGui::BeginCombo(MakeFixedLabel("settings.thermal_pal_key", "combo_th_pal_key").c_str(), VirtualKeyLabel(globalCfg.thermalPaletteKey))) {
				for (int k = 'A'; k <= 'Z'; ++k) {
					if (ImGui::Selectable(VirtualKeyLabel(k), globalCfg.thermalPaletteKey == k)) {
						globalCfg.thermalPaletteKey = k;
						globalChanged = true;
					}
				}
				ImGui::EndCombo();
			}
			ImGui::PopItemWidth();
		}

		if (ImGui::CollapsingHeader(MakeFixedLabel("settings.workbench_header", "hdr_global_workbench").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			if (ImGui::Checkbox(LOC("settings.auto_force_ads"), &globalCfg.autoForceAdsInWorkbench)) {
				globalChanged = true;
			}
			HelpMarker("chk.auto_ads.tip");

			if (ImGui::Checkbox(LOC("settings.open_3d_default"), &globalCfg.open3DPreviewByDefault)) {
				globalChanged = true;
			}
			HelpMarker("settings.open_3d_default.tip");
		}

		if (ImGui::CollapsingHeader(MakeFixedLabel("settings.render_header", "hdr_global_render").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			const auto extMods = Rendering::HookManager::Get().CachedRenderMods();
			const bool lockedPreUI = extMods.ForcePreUI();
			if (lockedPreUI) {
				ImGui::BeginDisabled();
				bool forcedOn = true;
				ImGui::Checkbox(LOC("settings.render_before_ui"), &forcedOn);
				ImGui::EndDisabled();
			} else if (ImGui::Checkbox(LOC("settings.render_before_ui"), &globalCfg.enableRenderBeforeUI)) {
				globalChanged = true;
			}
			HelpMarker("settings.render_before_ui.tip");

			ImGui::TextDisabled(
				"%s: CS=%s | Upscaler=%s | FG=%s | ENB=%s",
				LOC("settings.render_mods"),
				extMods.communityShaders ? LOC("settings.state_on") : LOC("settings.state_off"),
				extMods.fallout4Upscaler ? LOC("settings.state_on") : LOC("settings.state_off"),
				extMods.frameGeneration ? LOC("settings.state_on") : LOC("settings.state_off"),
				extMods.enbLoaded ? LOC("settings.state_on") : LOC("settings.state_off"));
		}

		if (globalChanged) {
			if (!Gameplay::ScopeRepository::Get().SaveGlobalConfig(globalCfg)) {
				SetStatusBanner(LOC("msg.save_failed"), BannerLevel::kError);
			} else {
				SetStatusBanner(LOC("msg.global_saved"), BannerLevel::kInfo);
				if (originalLanguage != globalCfg.language && LocalizationManager::Get().LoadLanguage(globalCfg.language)) {
					m_pendingFontRebuild = true;
				}
			}
		}
	}
}
