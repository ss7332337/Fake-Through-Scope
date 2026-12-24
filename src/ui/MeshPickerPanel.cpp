#include "ui/ImGuiManager.h"
#include "compat/EngineCompat.h"
#include "gameplay/ScopedMeshModifier.h"
#include "gameplay/ScopeStanceMachine.h"
#include "gameplay/ZoomDataController.h"
#include "rendering/ScopeRenderer.h"
#include "ui/LocalizationManager.h"
#include "ui/UiHelpers.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <set>

namespace FTS::UI
{
	using Detail::CaseInsensitiveContains;
	using Detail::HelpMarker;
	using Detail::MakeFixedLabel;

	void ImGuiManager::DrawLensAndAlignTab(const Gameplay::EquippedWeaponContext& ctx)
	{
		if (!ctx.hasGun || !m_hasActiveDraft) {
			ImGui::TextDisabled("%s", LOC("empty.need_patch"));
			return;
		}

		auto ch = GetEditingChannel();
		bool changed = false;

		auto snapEyepieceToSightline = [&]() {
			Gameplay::EditorMeshActionRequest req{};
			req.type = Gameplay::EditorMeshActionType::kSnapEyepieceToSightline;
			req.channelIndex = m_editingChannelIndex;
			req.generation = m_boundGeneration;
			req.draftSnapshot = m_draft;
			Gameplay::ScopeStanceMachine::Get().QueueEditorMeshAction(std::move(req));
		};

		auto snapProceduralDiscToMesh = [&](const std::string& meshRelPath, bool isGlassOrEffectMesh) {
			Gameplay::EditorMeshActionRequest req{};
			req.type = Gameplay::EditorMeshActionType::kSnapProceduralDiscToMesh;
			req.channelIndex = m_editingChannelIndex;
			req.targetMeshPath = meshRelPath;
			req.isGlassOrEffectMesh = isGlassOrEffectMesh;
			req.generation = m_boundGeneration;
			req.draftSnapshot = m_draft;
			Gameplay::ScopeStanceMachine::Get().QueueEditorMeshAction(std::move(req));
		};

		// 1. Lens Mode selector (clear mutually exclusive radio bar instead of conflicting buttons)
		int lensMode = ch.optics.legacy2DMode ? 2 : (ch.meshRules.builtinEyepiece.enabled ? 0 : 1);
		ImGui::TextDisabled("%s", LOC("align.lens_mode_label"));
		ImGui::SameLine();
		if (ImGui::RadioButton(LOC("align.mode_procedural"), &lensMode, 0)) {
			ch.optics.legacy2DMode = false;
			const bool wasDisabled = !ch.meshRules.builtinEyepiece.enabled;
			ch.meshRules.builtinEyepiece.enabled = true;
			if (wasDisabled) {
				auto& be = ch.meshRules.builtinEyepiece;
				if (!ch.meshRules.carrierNodePath.empty()) {
					snapProceduralDiscToMesh(ch.meshRules.carrierNodePath, true);
				} else if (std::abs(be.localOffset[0]) < 1e-3f &&
				           std::abs(be.localOffset[1]) < 1e-3f &&
				           std::abs(be.localOffset[2]) < 1e-3f) {
					snapEyepieceToSightline();
				}
			}
			changed = true;
		}
		HelpMarker("mesh.builtin_enable.tip");
		ImGui::SameLine();
		if (ImGui::RadioButton(LOC("align.mode_carrier"), &lensMode, 1)) {
			ch.optics.legacy2DMode = false;
			ch.meshRules.builtinEyepiece.enabled = false;
			changed = true;
		}
		ImGui::SameLine();
		if (ImGui::RadioButton(LOC("align.mode_legacy2d"), &lensMode, 2)) {
			ch.optics.legacy2DMode = true;
			// Clear untouched default rectSize so Legacy 2D overlay size controls take effect immediately.
			if (std::abs(ch.optics.rectSize[0] - 0.35f) < 1e-4f &&
				std::abs(ch.optics.rectSize[1] - 0.25f) < 1e-4f &&
				std::abs(ch.optics.rectSize[2] - 0.65f) < 1e-4f &&
				std::abs(ch.optics.rectSize[3] - 0.75f) < 1e-4f) {
				ch.optics.rectSize = { 0.0f, 0.0f, 0.0f, 0.0f };
			}
			changed = true;
		}
		HelpMarker("optics.legacy_2d.tip");
		ImGui::Spacing();

		// 2. ADS Camera & Vanilla Scope Override (always right next to 3D lens alignment)
		if (ImGui::CollapsingHeader(MakeFixedLabel("optics.zoomdata_header", "hdr_zoomdata").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			changed |= ImGui::Checkbox(LOC("optics.suppress_vanilla"), &ch.zoomData.suppressVanillaScopeMenu);
			HelpMarker("optics.suppress_vanilla.tip");

			if (ImGui::Checkbox(LOC("optics.enable_zoomdata"), &ch.zoomData.enableOverwrite)) {
				if (ch.zoomData.enableOverwrite) {
					Foundation::ZoomDataSettings liveZ{};
					const bool hasLive = Gameplay::ZoomDataController::Get().ReadCurrentLiveZoom(ctx.instanceData, liveZ);
					if (hasLive) {
						ch.zoomData.fovMult = liveZ.fovMult;
						if (ch.zoomData.offsetMode == Foundation::ZoomOffsetMode::kRelativeDelta) {
							ch.zoomData.offsetX = 0.0f;
							ch.zoomData.offsetY = 0.0f;
							ch.zoomData.offsetZ = 0.0f;
						} else {
							ch.zoomData.offsetX = liveZ.offsetX;
							ch.zoomData.offsetY = liveZ.offsetY;
							ch.zoomData.offsetZ = liveZ.offsetZ;
						}
					}
				}
				changed = true;
			}
			HelpMarker("optics.enable_zoomdata.tip");

			if (ch.zoomData.enableOverwrite) {
				bool isRelative = (ch.zoomData.offsetMode == Foundation::ZoomOffsetMode::kRelativeDelta);
				if (ImGui::Checkbox(LOC("optics.zoom_relative_mode"), &isRelative)) {
					Foundation::ZoomDataSettings nativeBase{};
					const bool hasNative = Gameplay::ZoomDataController::Get().ReadCurrentLiveZoom(ctx.instanceData, nativeBase);
					if (isRelative) {
						ch.zoomData.offsetMode = Foundation::ZoomOffsetMode::kRelativeDelta;
						if (hasNative) {
							ch.zoomData.offsetX -= nativeBase.offsetX;
							ch.zoomData.offsetY -= nativeBase.offsetY;
							ch.zoomData.offsetZ -= nativeBase.offsetZ;
						}
					} else {
						ch.zoomData.offsetMode = Foundation::ZoomOffsetMode::kAbsolute;
						if (hasNative) {
							ch.zoomData.offsetX += nativeBase.offsetX;
							ch.zoomData.offsetY += nativeBase.offsetY;
							ch.zoomData.offsetZ += nativeBase.offsetZ;
						}
					}
					changed = true;
				}
				HelpMarker("optics.zoom_relative_mode.tip");
				if (isRelative) {
					ImGui::SameLine();
					if (ImGui::SmallButton(LOC("optics.zoom_zero_delta"))) {
						ch.zoomData.offsetX = 0.0f;
						ch.zoomData.offsetY = 0.0f;
						ch.zoomData.offsetZ = 0.0f;
						changed = true;
					}
				}

				ImGui::PushItemWidth(-185.0f);
				changed |= ImGui::SliderFloat(LOC("optics.fov_mult"), &ch.zoomData.fovMult, 0.50f, 4.00f, "%.3f");
				changed |= ImGui::DragFloat(LOC("optics.cam_x"), &ch.zoomData.offsetX, 0.05f, -40.0f, 40.0f, "%.3f");
				changed |= ImGui::DragFloat(LOC("optics.cam_y"), &ch.zoomData.offsetY, 0.05f, -40.0f, 40.0f, "%.3f");
				changed |= ImGui::DragFloat(LOC("optics.cam_z"), &ch.zoomData.offsetZ, 0.05f, -40.0f, 40.0f, "%.3f");
				ImGui::PopItemWidth();
			}
		}

		// 3. Mode-specific Lens Position & Geometry section
		if (lensMode == 0) {
			if (ImGui::CollapsingHeader(MakeFixedLabel("mesh.builtin_header", "hdr_builtin_lens").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
				auto& be = ch.meshRules.builtinEyepiece;
				if (ImGui::SmallButton(LOC("mesh.snap_sightline"))) {
					snapEyepieceToSightline();
					changed = true;
				}
				HelpMarker("mesh.snap_sightline.tip");
				ImGui::SameLine();
				if (ImGui::SmallButton(LOC("align.open_3d_snap"))) {
					m_preview3DWidget.SetClickMode(PreviewClickActionMode::kSnapEyepieceLens);
					m_preview3DWindowOpen = true;
					m_focusPreview3DWindow = true;
				}
				HelpMarker("align.open_3d_snap.tip");

				// Attach node input + quick dropdown of parent nodes from current weapon
				ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - 210.0f));
				changed |= ImGui::InputTextWithHint(
					MakeFixedLabel("mesh.attach_bone", "be_attach").c_str(),
					LOC("mesh.attach_bone_hint"),
					&be.attachNodePath);
				if (!m_cachedMeshes.empty()) {
					ImGui::SameLine();
					if (ImGui::BeginCombo("##attachpick", LOC("optics.reticle_browse"), ImGuiComboFlags_NoPreview)) {
						if (ImGui::Selectable(LOC("mesh.attach_bone_hint"), be.attachNodePath.empty())) {
							be.attachNodePath.clear();
							changed = true;
						}
						std::set<std::string> uniqueParents;
						for (const auto& entry : m_cachedMeshes) {
							if (const auto sl = entry.relativePath.rfind('/'); sl != std::string::npos) {
								uniqueParents.insert(entry.relativePath.substr(0, sl));
							}
						}
						for (const auto& parentPath : uniqueParents) {
							if (ImGui::Selectable(parentPath.c_str(), be.attachNodePath == parentPath)) {
								be.attachNodePath = parentPath;
								changed = true;
							}
						}
						ImGui::EndCombo();
					}
				}

				ImGui::PushItemWidth(-185.0f);
				changed |= ImGui::DragFloat3(LOC("mesh.local_offset"), be.localOffset.data(), 0.02f, -60.0f, 60.0f, "%.3f");
				changed |= ImGui::DragFloat3(LOC("mesh.local_rotation"), be.localRotation.data(), 0.25f, -90.0f, 90.0f, "%.2f");
				if (ImGui::Checkbox(LOC("mesh.builtin_rect"), &be.isRectangular)) {
					if (be.isRectangular && be.innerHeight <= 0.0f) {
						be.innerHeight = be.innerRadius;
					}
					changed = true;
				}
				if (be.isRectangular) {
					float dims[2]{ be.EffectiveHalfWidth(), be.EffectiveHalfHeight() };
					if (ImGui::DragFloat2(LOC("mesh.rect_size"), dims, 0.02f, 0.20f, 8.0f, "%.3f")) {
						be.innerRadius = std::clamp(dims[0], 0.20f, 8.0f);
						be.innerHeight = std::clamp(dims[1], 0.20f, 8.0f);
						changed = true;
					}
				} else {
					changed |= ImGui::SliderFloat(LOC("mesh.disc_radius"), &be.innerRadius, 0.20f, 8.0f, "%.3f");
				}
				ImGui::PopItemWidth();

				changed |= ImGui::Checkbox(LOC("mesh.builtin_ring"), &be.showHousingRing);
				HelpMarker("mesh.builtin_ring.tip");
				if (be.showHousingRing) {
					ImGui::PushItemWidth(-185.0f);
					changed |= ImGui::SliderFloat(LOC("mesh.ring_outer"), &be.outerRadius, be.innerRadius + 0.05f, 10.0f, "%.2f");
					changed |= ImGui::SliderFloat(LOC("mesh.ring_depth"), &be.tubeDepth, 0.20f, 12.0f, "%.2f");
					ImGui::PopItemWidth();
				}
				be.outerRadius = std::max(be.outerRadius, be.innerRadius + 0.05f);
			}
		} else if (lensMode == 1) {
			if (ImGui::CollapsingHeader(MakeFixedLabel("align.carrier_header", "hdr_carrier_align").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
				if (!ch.meshRules.carrierNodePath.empty()) {
					ImGui::TextColored(ImVec4(0.40f, 0.92f, 0.55f, 1.0f), "%s: %s",
						LOC("mesh.carrier_label"), ch.meshRules.carrierNodePath.c_str());
					if (ImGui::SmallButton(LOC("mesh.clear_carrier"))) {
						ch.meshRules.carrierNodePath.clear();
						changed = true;
					}
					ImGui::SameLine();
					if (ImGui::SmallButton(LOC("mesh.overlap_prompt"))) {
						Gameplay::EditorMeshActionRequest req{};
						req.type = Gameplay::EditorMeshActionType::kFindOverlappingSiblings;
						req.channelIndex = m_editingChannelIndex;
						req.targetMeshPath = ch.meshRules.carrierNodePath;
						req.generation = m_boundGeneration;
						req.draftSnapshot = m_draft;
						Gameplay::ScopeStanceMachine::Get().QueueEditorMeshAction(std::move(req));
					}
					HelpMarker("mesh.overlap_prompt.tip");
				} else {
					ImGui::TextDisabled("%s", LOC("align.carrier_empty"));
				}

				if (ImGui::Checkbox(LOC("optics.local_uv_mask"), &ch.optics.useLocalUvMask)) {
					if (ch.optics.useLocalUvMask && ch.optics.isCircle && std::abs(ch.optics.rectSize[0] - 0.35f) < 1e-3f) {
						ch.optics.rectSize[0] = 0.73f;
					}
					changed = true;
				}
				HelpMarker("optics.local_uv_mask.tip");
				if (ch.optics.useLocalUvMask) {
					if (ImGui::Checkbox(LOC("optics.legacy_circle"), &ch.optics.isCircle)) {
						if (ch.optics.isCircle) {
							if (ch.optics.rectSize[0] < 0.30f || ch.optics.rectSize[0] > 1.10f) {
								ch.optics.rectSize[0] = 0.73f;
							}
						} else {
							const bool isCircleSentinel =
								(ch.optics.rectSize[1] == 0.0f && ch.optics.rectSize[2] == 1.0f && ch.optics.rectSize[3] == 1.0f);
							const bool invalidRect =
								(ch.optics.rectSize[2] <= ch.optics.rectSize[0] + 0.02f) ||
								(ch.optics.rectSize[3] <= ch.optics.rectSize[1] + 0.02f);
							if (isCircleSentinel || invalidRect) {
								ch.optics.rectSize = { 0.15f, 0.15f, 0.85f, 0.85f };
							}
						}
						changed = true;
					}
					ImGui::PushItemWidth(-185.0f);
					if (ch.optics.isCircle) {
						changed |= ImGui::SliderFloat(LOC("optics.uv_diam"), &ch.optics.rectSize[0], 0.30f, 1.10f, "%.3f");
					} else {
						const float curL = ch.optics.rectSize[0];
						const float curT = ch.optics.rectSize[1];
						const float curR = ch.optics.rectSize[2];
						const float curB = ch.optics.rectSize[3];
						const bool validRect = (curR > curL + 0.02f) && (curB > curT + 0.02f);
						const float cx = validRect ? (curL + curR) * 0.5f : 0.5f;
						const float cy = validRect ? (curT + curB) * 0.5f : 0.5f;
						float rectWH[2]{
							validRect ? std::clamp(curR - curL, 0.05f, 1.0f) : 0.70f,
							validRect ? std::clamp(curB - curT, 0.05f, 1.0f) : 0.70f
						};
						if (ImGui::DragFloat2(LOC("optics.uv_rect_size"), rectWH, 0.01f, 0.05f, 1.0f, "%.3f")) {
							const float hw = std::clamp(rectWH[0], 0.05f, 1.0f) * 0.5f;
							const float hh = std::clamp(rectWH[1], 0.05f, 1.0f) * 0.5f;
							ch.optics.rectSize = {
								std::clamp(cx - hw, 0.0f, 1.0f),
								std::clamp(cy - hh, 0.0f, 1.0f),
								std::clamp(cx + hw, 0.0f, 1.0f),
								std::clamp(cy + hh, 0.0f, 1.0f)
							};
							changed = true;
						}
					}
					changed |= ImGui::DragFloat2(LOC("optics.uv_offset"), ch.optics.positionOffset.data(), 0.005f, -0.50f, 0.50f, "%.3f");
					ImGui::PopItemWidth();
				}
			}
		} else {
			if (ImGui::CollapsingHeader(MakeFixedLabel("optics.legacy_2d", "hdr_legacy2d").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
				if (ImGui::Checkbox(LOC("optics.legacy_circle"), &ch.optics.isCircle)) {
					if (!ch.optics.isCircle &&
						std::abs(ch.optics.rectSize[0] - 0.35f) < 1e-4f &&
						std::abs(ch.optics.rectSize[1] - 0.25f) < 1e-4f &&
						std::abs(ch.optics.rectSize[2] - 0.65f) < 1e-4f &&
						std::abs(ch.optics.rectSize[3] - 0.75f) < 1e-4f) {
						ch.optics.rectSize = { 0.0f, 0.0f, 0.0f, 0.0f };
					}
					changed = true;
				}
				ImGui::PushItemWidth(-185.0f);
				if (ImGui::DragFloat2(LOC("optics.legacy_size"), ch.optics.size.data(), 2.0f, 64.0f, 2160.0f, "%.0f px")) {
					ch.optics.rectSize = { 0.0f, 0.0f, 0.0f, 0.0f };
					changed = true;
				}
				changed |= ImGui::DragFloat2(LOC("optics.legacy_offset"), ch.optics.positionOffset.data(), 1.0f, -1000.0f, 1000.0f, "%.0f px");
				ImGui::PopItemWidth();
			}
		}

		if (changed) {
			PublishLiveDraft();
		}
	}

	void ImGuiManager::DrawBoreAndPartsTab(const Gameplay::EquippedWeaponContext& ctx)
	{
		if (!ctx.hasGun || !m_hasActiveDraft) {
			ImGui::TextDisabled("%s", LOC("empty.need_patch"));
			return;
		}

		auto ch = GetEditingChannel();

		// Quick launch bar for the independent Dockable 3D Preview Window (pre-selected to the exact click mode)
		ImGui::AlignTextToFramePadding();
		ImGui::TextDisabled("%s", LOC("bore.quick_3d_label"));
		ImGui::SameLine();
		if (ImGui::Button(LOC("bore.open_3d_flood"))) {
			m_preview3DWidget.SetClickMode(PreviewClickActionMode::kSmartFaceFlood);
			m_preview3DWindowOpen = true;
			m_focusPreview3DWindow = true;
		}
		ImGui::SameLine();
		if (ImGui::Button(LOC("bore.open_3d_bore"))) {
			m_preview3DWidget.SetClickMode(PreviewClickActionMode::kSmartBorePunch);
			m_preview3DWindowOpen = true;
			m_focusPreview3DWindow = true;
		}
		ImGui::SameLine();
		if (ImGui::Button(LOC("bore.open_3d_tri"))) {
			m_preview3DWidget.SetClickMode(PreviewClickActionMode::kToggleTriangleBrush);
			m_preview3DWindowOpen = true;
			m_focusPreview3DWindow = true;
		}
		ImGui::SameLine();
		if (ImGui::Button(LOC("bore.open_3d_island"))) {
			m_preview3DWidget.SetClickMode(PreviewClickActionMode::kToggleIslandCull);
			m_preview3DWindowOpen = true;
			m_focusPreview3DWindow = true;
		}
		ImGui::SameLine();
		if (ImGui::Button(LOC("bore.open_3d_mesh"))) {
			m_preview3DWidget.SetClickMode(PreviewClickActionMode::kToggleWholeMesh);
			m_preview3DWindowOpen = true;
			m_focusPreview3DWindow = true;
		}
		ImGui::SameLine();
		if (ImGui::Button(LOC("mesh.refresh"))) {
			Gameplay::WeaponStateTracker::Get().RequestCandidateMeshRefresh();
		}
		ImGui::TextDisabled("%s", LOC("bore.workflow_hint"));
		ImGui::Spacing();

		constexpr ImGuiTableFlags tableFlags =
			ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
		const float colPad = ImGui::GetStyle().FramePadding.x * 2.0f + 14.0f;
		const float colHideW = std::max(54.0f, ImGui::CalcTextSize(LOC("mesh.col_hide")).x + colPad);

		// 1. Active Monolithic Bore & Sub-Part (Island) Culling Rules — placed at top.
		const std::string submeshHdr = std::format("{} ({})###hdr_submesh_cull",
			LOC("mesh.submesh_header"), ch.meshRules.submeshCullRules.size());
		if (ImGui::CollapsingHeader(submeshHdr.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			if (ch.meshRules.submeshCullRules.empty()) {
				ImGui::TextDisabled("%s", LOC("bore.empty_rules"));
			} else {
				const auto inspectSnaps = Rendering::ScopeRenderer::Get().GetSubmeshInspectSnapshots();

				for (std::size_t rIdx = 0; rIdx < ch.meshRules.submeshCullRules.size();) {
					ImGui::PushID(static_cast<int>(rIdx + 3000));
					auto& rule = ch.meshRules.submeshCullRules[rIdx];

					const Rendering::SubmeshInspectSnapshot* matchedSnap = nullptr;
					for (const auto& s : inspectSnaps) {
						if (s.nodePath == rule.nodePath) {
							matchedSnap = &s;
							break;
						}
					}

					const bool isInspected = (!m_selectedInspectSubmeshPath.empty() && m_selectedInspectSubmeshPath == rule.nodePath);
					const ImVec4 pathCol = isInspected ? ImVec4(0.32f, 0.96f, 1.00f, 1.0f) : ImVec4(0.45f, 0.92f, 0.88f, 1.0f);
					ImGui::TextColored(pathCol, "%s%s", isInspected ? "> " : "", rule.nodePath.c_str());
					if (ImGui::IsItemHovered()) {
						m_hoveredMeshPath = rule.nodePath;
						m_externalHoveredMeshPath = rule.nodePath;
					}
					if (matchedSnap) {
						ImGui::SameLine();
						const std::string statsStr = LocalizationManager::Get().TrFormat(
							"mesh.submesh_stats",
							std::to_string(matchedSnap->culledTriangles),
							std::to_string(matchedSnap->totalTriangles));
						ImGui::TextDisabled("(%s)", statsStr.c_str());
					}
					ImGui::SameLine();
					if (ImGui::SmallButton(LOC("mesh.transform_remove"))) {
						ch.meshRules.submeshCullRules.erase(
							ch.meshRules.submeshCullRules.begin() + static_cast<std::ptrdiff_t>(rIdx));
						PublishLiveDraft();
						ImGui::PopID();
						continue;
					}

					bool ruleChanged = false;
					ruleChanged |= ImGui::Checkbox(LOC("mesh.bore_enable"), &rule.enableBoreCylinder);
					if (rule.enableBoreCylinder) {
						ImGui::SameLine();
						ruleChanged |= ImGui::Checkbox(LOC("mesh.bore_sync"), &rule.syncWithBuiltinEyepiece);
						ImGui::PushItemWidth(-185.0f);
						if (rule.syncWithBuiltinEyepiece) {
							ruleChanged |= ImGui::SliderFloat(LOC("mesh.bore_scale"), &rule.boreRadiusScale, 0.40f, 1.80f, "%.2fx");
						} else {
							ruleChanged |= ImGui::DragFloat3(LOC("mesh.local_offset"), rule.localCenter.data(), 0.02f, -60.0f, 60.0f, "%.3f");
							ruleChanged |= ImGui::SliderFloat(LOC("mesh.bore_radius"), &rule.boreRadius, 0.15f, 8.0f, "%.3f");
						}
						ruleChanged |= ImGui::SliderFloat(LOC("mesh.bore_axial_back"), &rule.axialBack, 0.5f, 40.0f, "%.1f");
						ruleChanged |= ImGui::SliderFloat(LOC("mesh.bore_axial_fwd"), &rule.axialForward, 1.0f, 80.0f, "%.1f");
						ruleChanged |= ImGui::SliderFloat(LOC("mesh.bore_normal"), &rule.rimNormalThreshold, 0.05f, 0.90f, "%.2f");
						ImGui::PopItemWidth();
					}

					if (!rule.hiddenTriangles.empty() || !rule.protectedTriangles.empty()) {
						ImGui::TextDisabled("%s: -%zu / +%zu",
							LOC("bore.manual_tris_label"),
							rule.hiddenTriangles.size(),
							rule.protectedTriangles.size());
						ImGui::SameLine();
						if (ImGui::SmallButton(LOC("bore.clear_manual_tris"))) {
							rule.hiddenTriangles.clear();
							rule.protectedTriangles.clear();
							ruleChanged = true;
						}
					}

					if (matchedSnap && matchedSnap->islands.size() > 1) {
						ImGui::TextDisabled("%s (%zu / %zu)",
							LOC("mesh.islands_label"), rule.hiddenIslands.size(), matchedSnap->islands.size());
						if (!rule.hiddenIslands.empty()) {
							ImGui::SameLine();
							if (ImGui::SmallButton(LOC("bore.restore_all_islands"))) {
								rule.hiddenIslands.clear();
								ruleChanged = true;
							}
						}
						const float islTableH = std::min(150.0f, 28.0f + static_cast<float>(matchedSnap->islands.size()) * 24.0f);
						if (ImGui::BeginTable("SubmeshIslandsTable", 3, tableFlags, ImVec2(0.0f, islTableH))) {
							ImGui::TableSetupScrollFreeze(0, 1);
							ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, 64.0f);
							ImGui::TableSetupColumn(LOC("mesh.col_info"), ImGuiTableColumnFlags_WidthStretch);
							ImGui::TableSetupColumn(LOC("mesh.col_hide"), ImGuiTableColumnFlags_WidthFixed, colHideW);
							ImGui::TableHeadersRow();

							for (const auto& isl : matchedSnap->islands) {
								ImGui::PushID(static_cast<int>(isl.islandId));
								ImGui::TableNextRow();

								ImGui::TableSetColumnIndex(0);
								const std::string islName = std::format("#{}", isl.islandId);
								ImGui::Selectable(islName.c_str(), false, ImGuiSelectableFlags_AllowOverlap);
								if (ImGui::IsItemHovered()) {
									m_hoveredIslandNodePath = rule.nodePath;
									m_hoveredIslandId = static_cast<std::int32_t>(isl.islandId);
								}

								ImGui::TableSetColumnIndex(1);
								ImGui::Text("%u %s | r=%.2f | d=%.2f", isl.triangleCount, LOC("mesh.unit_tris"), isl.boundingRadius, isl.radialDistToAxis);

								ImGui::TableSetColumnIndex(2);
								auto hidIt = std::find(rule.hiddenIslands.begin(), rule.hiddenIslands.end(), isl.islandId);
								bool islHidden = (hidIt != rule.hiddenIslands.end());
								if (ImGui::Checkbox("##islhide", &islHidden)) {
									if (islHidden) {
										rule.hiddenIslands.push_back(isl.islandId);
									} else if (hidIt != rule.hiddenIslands.end()) {
										rule.hiddenIslands.erase(hidIt);
									}
									ruleChanged = true;
								}

								ImGui::PopID();
							}
							ImGui::EndTable();
						}
					}

					if (ruleChanged) {
						PublishLiveDraft();
					}
					ImGui::Separator();
					ImGui::PopID();
					++rIdx;
				}
			}
		}

		// 2. Weapon Mesh List (Hover blinks in both 1st-person and 3D Preview Window; Bore toggle is reversible)
		if (ImGui::CollapsingHeader(MakeFixedLabel("bore.mesh_list_header", "hdr_mesh_list").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
			ImGui::SetNextItemWidth(200.0f);
			ImGui::InputTextWithHint("##meshfilter", LOC("mesh.filter"), &m_meshSearchFilter);
			ImGui::SameLine();
			ImGui::Checkbox(LOC("mesh.only_center"), &m_filterCenterMeshesOnly);

			if (!ch.meshRules.hideNodePaths.empty()) {
				ImGui::SameLine();
				const std::string hiddenSummary = LocalizationManager::Get().TrFormat(
					"mesh.hidden_count",
					std::to_string(ch.meshRules.hideNodePaths.size()));
				ImGui::TextDisabled("| %s", hiddenSummary.c_str());
			}

			auto snapProceduralDiscToMesh = [&](const std::string& meshRelPath, bool isGlassOrEffectMesh) {
				Gameplay::EditorMeshActionRequest req{};
				req.type = Gameplay::EditorMeshActionType::kSnapProceduralDiscToMesh;
				req.channelIndex = m_editingChannelIndex;
				req.targetMeshPath = meshRelPath;
				req.isGlassOrEffectMesh = isGlassOrEffectMesh;
				req.generation = m_boundGeneration;
				req.draftSnapshot = m_draft;
				Gameplay::ScopeStanceMachine::Get().QueueEditorMeshAction(std::move(req));
			};

			auto punchMonolithicBoreOnMesh = [&](const std::string& meshRelPath) {
				Gameplay::EditorMeshActionRequest req{};
				req.type = Gameplay::EditorMeshActionType::kPunchMonolithicBoreOnMesh;
				req.channelIndex = m_editingChannelIndex;
				req.targetMeshPath = meshRelPath;
				req.generation = m_boundGeneration;
				req.draftSnapshot = m_draft;
				Gameplay::ScopeStanceMachine::Get().QueueEditorMeshAction(std::move(req));
			};

			const float colInfoW = std::max(96.0f, ImGui::CalcTextSize(LOC("mesh.col_info")).x + colPad);
			const float colProcW = std::max(
				ImGui::CalcTextSize(LOC("mesh.col_proc")).x,
				ImGui::CalcTextSize(LOC("mesh.snap_disc")).x) + colPad;
			const float colBoreW = std::max({
				ImGui::CalcTextSize(LOC("mesh.col_bore")).x,
				ImGui::CalcTextSize(LOC("mesh.punch_bore")).x,
				ImGui::CalcTextSize(LOC("mesh.bore_active")).x }) + colPad;
			const float colCarrierW = std::max({
				ImGui::CalcTextSize(LOC("mesh.col_carrier")).x,
				ImGui::CalcTextSize(LOC("mesh.set_carrier")).x,
				ImGui::CalcTextSize(LOC("mesh.is_carrier")).x }) + colPad;

			if (ImGui::BeginTable("WeaponMeshTable", 6, tableFlags, ImVec2(0.0f, 240.0f))) {
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn(LOC("mesh.col_path"), ImGuiTableColumnFlags_WidthStretch);
				ImGui::TableSetupColumn(LOC("mesh.col_info"), ImGuiTableColumnFlags_WidthFixed, colInfoW);
				ImGui::TableSetupColumn(LOC("mesh.col_proc"), ImGuiTableColumnFlags_WidthFixed, colProcW);
				ImGui::TableSetupColumn(LOC("mesh.col_bore"), ImGuiTableColumnFlags_WidthFixed, colBoreW);
				ImGui::TableSetupColumn(LOC("mesh.col_carrier"), ImGuiTableColumnFlags_WidthFixed, colCarrierW);
				ImGui::TableSetupColumn(LOC("mesh.col_hide"), ImGuiTableColumnFlags_WidthFixed, colHideW);
				ImGui::TableHeadersRow();

				for (std::size_t i = 0; i < m_cachedMeshes.size(); ++i) {
					const auto& entry = m_cachedMeshes[i];
					if (m_filterCenterMeshesOnly && !entry.isLikelyCenterLens) {
						continue;
					}
					if (!CaseInsensitiveContains(entry.relativePath, m_meshSearchFilter)) {
						continue;
					}

					ImGui::PushID(static_cast<int>(i));
					ImGui::TableNextRow();

					ImGui::TableSetColumnIndex(0);
					const bool isSelectedRow = (!m_selectedInspectSubmeshPath.empty() && m_selectedInspectSubmeshPath == entry.relativePath);
					const std::string label = std::format("{}{}{}",
						entry.isLikelyCenterLens ? "★ " : "  ",
						entry.hasAlphaOrEffect ? (std::string(LOC("mesh.glass_badge")) + " ") : "",
						entry.relativePath);
					if (ImGui::Selectable(label.c_str(), isSelectedRow, ImGuiSelectableFlags_AllowOverlap)) {
						m_selectedInspectSubmeshPath = entry.relativePath;
					}
					if (ImGui::IsItemHovered()) {
						m_hoveredMeshPath = entry.relativePath;
						m_externalHoveredMeshPath = entry.relativePath;
					}

					ImGui::TableSetColumnIndex(1);
					ImGui::Text("%u | r=%.1f", entry.numTriangles, entry.boundRadius);

					ImGui::TableSetColumnIndex(2);
					if (ImGui::SmallButton(LOC("mesh.snap_disc"))) {
						snapProceduralDiscToMesh(entry.relativePath, entry.hasAlphaOrEffect);
					}
					if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
						ImGui::SetTooltip("%s", LOC("mesh.snap_disc.tip"));
					}

					ImGui::TableSetColumnIndex(3);
					auto boreIt = std::find_if(
						ch.meshRules.submeshCullRules.begin(),
						ch.meshRules.submeshCullRules.end(),
						[&](const Foundation::SubmeshCullRule& r) { return r.enabled && r.nodePath == entry.relativePath; });
					if (boreIt != ch.meshRules.submeshCullRules.end()) {
						ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.44f, 0.40f, 0.95f));
						ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.60f, 0.22f, 0.22f, 0.95f));
						if (ImGui::SmallButton(LOC("mesh.bore_active"))) {
							ch.meshRules.submeshCullRules.erase(boreIt);
							PublishLiveDraft();
						}
						ImGui::PopStyleColor(2);
						if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
							ImGui::SetTooltip("%s", LOC("bore.click_to_remove"));
						}
					} else if (ImGui::SmallButton(LOC("mesh.punch_bore"))) {
						m_selectedInspectSubmeshPath = entry.relativePath;
						punchMonolithicBoreOnMesh(entry.relativePath);
					} else if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
						ImGui::SetTooltip("%s", LOC("mesh.punch_bore.tip"));
					}

					ImGui::TableSetColumnIndex(4);
					const bool isCarrier = (ch.meshRules.carrierNodePath == entry.relativePath);
					if (isCarrier) {
						ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.50f, 1.0f), "%s", LOC("mesh.is_carrier"));
					} else if (ImGui::SmallButton(LOC("mesh.set_carrier"))) {
						ch.meshRules.carrierNodePath = entry.relativePath;
						ch.meshRules.builtinEyepiece.enabled = false;
						ch.optics.legacy2DMode = false;
						std::erase(ch.meshRules.hideNodePaths, entry.relativePath);
						PublishLiveDraft();
					}

					ImGui::TableSetColumnIndex(5);
					auto hideIt = std::find(
						ch.meshRules.hideNodePaths.begin(),
						ch.meshRules.hideNodePaths.end(),
						entry.relativePath);
					bool hidden = (hideIt != ch.meshRules.hideNodePaths.end());
					if (ImGui::Checkbox("##hide", &hidden)) {
						if (hidden) {
							ch.meshRules.hideNodePaths.push_back(entry.relativePath);
						} else if (hideIt != ch.meshRules.hideNodePaths.end()) {
							ch.meshRules.hideNodePaths.erase(hideIt);
						}
						PublishLiveDraft();
					}

					ImGui::PopID();
				}
				ImGui::EndTable();
			}
		}

		// 3. ADS Mesh Local Transform Overrides (collapsed by default, with node picker combo)
		if (ImGui::CollapsingHeader(MakeFixedLabel("mesh.transform_header", "hdr_mesh_transforms").c_str())) {
			ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - 160.0f));
			ImGui::InputTextWithHint("##newtfpath", LOC("mesh.transform_hint"), &m_newTransformPathInput);
			if (!m_cachedMeshes.empty()) {
				ImGui::SameLine();
				if (ImGui::BeginCombo("##tfpick", LOC("optics.reticle_browse"), ImGuiComboFlags_NoPreview)) {
					for (const auto& entry : m_cachedMeshes) {
						if (ImGui::Selectable(entry.relativePath.c_str(), m_newTransformPathInput == entry.relativePath)) {
							m_newTransformPathInput = entry.relativePath;
						}
					}
					ImGui::EndCombo();
				}
			}
			ImGui::SameLine();
			if (ImGui::Button(LOC("mesh.transform_add")) && !m_newTransformPathInput.empty()) {
				ch.meshRules.transformOverrides.push_back({ m_newTransformPathInput });
				m_newTransformPathInput.clear();
				PublishLiveDraft();
			}

			for (std::size_t i = 0; i < ch.meshRules.transformOverrides.size();) {
				ImGui::PushID(static_cast<int>(i + 1000));
				auto& ov = ch.meshRules.transformOverrides[i];
				ImGui::Text("%s: %s", LOC("mesh.transform_node"), ov.nodePath.c_str());
				ImGui::SameLine();
				if (ImGui::SmallButton(LOC("mesh.transform_remove"))) {
					ch.meshRules.transformOverrides.erase(
						ch.meshRules.transformOverrides.begin() + static_cast<std::ptrdiff_t>(i));
					PublishLiveDraft();
					ImGui::PopID();
					continue;
				}
				bool tfChanged = false;
				ImGui::PushItemWidth(-185.0f);
				tfChanged |= ImGui::DragFloat3(LOC("mesh.transform_pos"), ov.deltaTranslate.data(), 0.05f, -50.0f, 50.0f);
				tfChanged |= ImGui::DragFloat3(LOC("mesh.transform_rot"), ov.deltaRotateDeg.data(), 0.5f, -180.0f, 180.0f, "%.1f°");
				tfChanged |= ImGui::DragFloat(LOC("mesh.transform_scale"), &ov.scaleMultiplier, 0.01f, 0.01f, 10.0f);
				ImGui::PopItemWidth();
				if (tfChanged) PublishLiveDraft();
				ImGui::PopID();
				++i;
			}
		}
	}
}
