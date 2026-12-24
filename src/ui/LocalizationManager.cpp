#include "ui/LocalizationManager.h"

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>

namespace FTS::UI
{
	namespace
	{
		std::string WideToAscii(const wchar_t* wide)
		{
			std::string out;
			if (!wide) {
				return out;
			}
			for (const wchar_t* p = wide; *p != L'\0'; ++p) {
				if (*p < 0x80) {
					out.push_back(static_cast<char>(*p));
				}
			}
			return out;
		}

		void ReplaceAll(std::string& target, std::string_view from, std::string_view to)
		{
			if (from.empty()) {
				return;
			}
			std::size_t pos = 0;
			while ((pos = target.find(from, pos)) != std::string::npos) {
				target.replace(pos, from.size(), to);
				pos += to.size();
			}
		}
	}

	LocalizationManager& LocalizationManager::Get() noexcept
	{
		static LocalizationManager instance;
		return instance;
	}

	std::string LocalizationManager::DetectSystemLanguage()
	{
		wchar_t localeBuf[LOCALE_NAME_MAX_LENGTH]{};
		// Prefer UI language first so Windows display language matches what the user actually reads.
		const LANGID uiLangId = ::GetUserDefaultUILanguage();
		if (uiLangId != 0 &&
			::LCIDToLocaleName(MAKELCID(uiLangId, SORT_DEFAULT), localeBuf, LOCALE_NAME_MAX_LENGTH, 0) > 0) {
			const std::string tag = WideToAscii(localeBuf);
			if (!tag.empty()) {
				return std::string(Foundation::ResolveLocaleToLanguageCode(tag));
			}
		}

		if (::GetUserDefaultLocaleName(localeBuf, LOCALE_NAME_MAX_LENGTH) > 0) {
			const std::string tag = WideToAscii(localeBuf);
			if (!tag.empty()) {
				return std::string(Foundation::ResolveLocaleToLanguageCode(tag));
			}
		}

		return std::string(Foundation::kDefaultFallbackLanguageCode);
	}

	LocalizationManager::LocalizationManager()
	{
		PopulateBuiltinEn();
		m_detectedSystemLang = DetectSystemLanguage();
		LoadLanguage(Foundation::kAutoLanguageCode);
	}

	void LocalizationManager::PopulateBuiltinEn()
	{
		m_fallbackEn = {
			{ "window.title", "FakeThroughScope Workbench" },
			{ "window.unsaved_tag", "Unsaved" },
			{ "status.no_gun", "Hold a firearm in 1st-person to edit scope patches." },
			{ "status.weapon", "Weapon" },
			{ "status.optic_omod", "Optic / Mod" },
			{ "status.optic_badge", "[Optic]" },
			{ "status.config_esp_free", "Patch: v2 (ESP-Free)" },
			{ "status.config_legacy", "Patch: Legacy FTS_*" },
			{ "status.config_none", "No Patch" },
			{ "status.scope_active", "ACTIVE" },
			{ "status.scope_standby", "STANDBY" },
			{ "btn.create_omod_patch", "+ Optic Patch (Shared)" },
			{ "btn.create_omod_patch.tip", "Bind to the selected optic OMOD so every weapon using this optic shares it automatically." },
			{ "btn.create_weap_patch", "+ Weapon Patch" },
			{ "btn.create_weap_patch.tip", "Bind this patch only to the current weapon." },
			{ "btn.new_patch_menu", "New / Replace..." },
			{ "btn.confirm_overwrite", "Replace unsaved draft?" },
			{ "btn.cancel", "Cancel" },
			{ "btn.upgrade_legacy", "Upgrade to v2" },
			{ "btn.upgrade_legacy.tip", "Convert this legacy keyword patch into an ESP-free v2 JSON patch." },
			{ "btn.save", "Save" },
			{ "btn.revert", "Revert" },
			{ "btn.revert_confirm", "Confirm" },
			{ "btn.delete", "Delete" },
			{ "btn.delete_confirm", "Confirm Delete" },
			{ "btn.toggle_3d_preview", "3D View" },
			{ "btn.toggle_3d_preview.tip", "Toggle the dockable 3D Optic Picker window." },
			{ "btn.add_channel", "+ Sub-Optic" },
			{ "btn.add_channel.tip", "Add a secondary optic slot for 45° canted sights, top red dots, or flip magnifiers." },
			{ "channel.preset_canted", "45° Canted Sight" },
			{ "channel.preset_piggyback", "Top Sight (0°)" },
			{ "channel.preset_coaxial", "Coaxial Magnifier" },
			{ "channel.name_canted", "Canted 45°" },
			{ "channel.name_piggyback", "Top Sight" },
			{ "channel.name_coaxial", "Magnifier" },
			{ "channel.bar_label", "Slot:" },
			{ "channel.primary_default", "Primary" },
			{ "channel.label_hint", "Slot Name" },
			{ "channel.lock_preview", "Lock Preview" },
			{ "channel.remove", "Remove" },
			{ "coexist.yielded_to_tts", "Handled by TTS" },
			{ "coexist.overriding_tts", "FTS Override Active" },
			{ "coexist.override_tts", "Use FTS" },
			{ "coexist.override_tts.tip", "When checked and saved, FakeThroughScope takes priority on this weapon even if TrueThroughScope also matches." },
			{ "chk.force_ads", "Hold ADS" },
			{ "chk.force_ads.tip", "Keep the weapon raised in sights while editing to preview the lens live." },
			{ "chk.auto_ads", "Auto ADS" },
			{ "chk.auto_ads.tip", "Saved globally: automatically raise the weapon into ADS when opening the Workbench." },
			{ "chk.align_cross", "Crosshair" },
			{ "chk.align_cross.tip", "Draw a screen-center guide crosshair while the Workbench is open." },
			{ "align.style_btn", "Style" },
			{ "align.popup_title", "Crosshair Style" },
			{ "align.fullscreen", "Full Screen" },
			{ "align.short_cross", "Center Cross" },
			{ "align.thickness", "Thickness" },
			{ "align.color", "Color" },
			{ "align.reset", "Reset" },
			{ "tab.lens_align", "1. Lens & Align" },
			{ "tab.bore_parts", "2. Bore & Parts" },
			{ "tab.optics_vision", "3. Optics & Vision" },
			{ "tab.stance_match", "4. Stance & Match" },
			{ "tab.settings", "5. Settings" },
			{ "empty.need_patch", "Create or match a patch above to edit settings." },
			{ "align.lens_mode_label", "Mode:" },
			{ "align.mode_procedural", "3D Lens Disc (Rec.)" },
			{ "align.mode_carrier", "Model Glass" },
			{ "align.mode_legacy2d", "Legacy 2D" },
			{ "mesh.builtin_enable.tip", "Places a clean flat 3D circular lens on the optic, avoiding distorted model glass UVs." },
			{ "optics.zoomdata_header", "ADS Camera & Vanilla Scope" },
			{ "optics.suppress_vanilla", "Block Vanilla Scope Screen" },
			{ "optics.suppress_vanilla.tip", "Blocks the vanilla 2D black scope overlay and fullscreen green night-vision filter." },
			{ "optics.enable_zoomdata", "Override ADS Camera & FOV" },
			{ "optics.enable_zoomdata.tip", "Tune ADS base world FOV and camera position live without editing an ESP." },
			{ "optics.zoom_relative_mode", "Relative Offset (Riser-Safe)" },
			{ "optics.zoom_relative_mode.tip", "Applies XYZ as an offset on top of native ZoomData so risers and shared optics stay aligned across weapons." },
			{ "optics.zoom_zero_delta", "Zero" },
			{ "optics.fov_mult", "ADS World FOV" },
			{ "optics.cam_x", "Cam Offset X (L/R)" },
			{ "optics.cam_y", "Cam Offset Y (F/B)" },
			{ "optics.cam_z", "Cam Offset Z (U/D)" },
			{ "mesh.builtin_header", "3D Lens Disc" },
			{ "mesh.snap_sightline", "Align Sightline" },
			{ "mesh.snap_sightline.tip", "Center the 3D lens disc onto the optic rail or current ADS sightline." },
			{ "align.open_3d_snap", "3D Pick..." },
			{ "align.open_3d_snap.tip", "Open the 3D View in Snap-Lens mode and left-click the rear eyepiece." },
			{ "mesh.attach_bone", "Attach Node" },
			{ "mesh.attach_bone_hint", "Empty = Weapon root" },
			{ "mesh.local_offset", "Local Offset" },
			{ "mesh.local_rotation", "Local Rotation" },
			{ "mesh.disc_radius", "Lens Radius" },
			{ "mesh.builtin_rect", "Rectangular Lens" },
			{ "mesh.rect_size", "Lens Half-Size (W/H)" },
			{ "mesh.builtin_ring", "Draw Eyepiece Ring" },
			{ "mesh.builtin_ring.tip", "Enable when hiding a solid vanilla scope body; disable if the scope model already has a hollow frame." },
			{ "mesh.ring_outer", "Outer Radius" },
			{ "mesh.ring_depth", "Ring Depth" },
			{ "align.carrier_header", "Model Glass Carrier" },
			{ "align.carrier_empty", "No carrier selected. Pick one in [2. Bore & Parts] or switch to 3D Lens Disc." },
			{ "mesh.carrier_label", "Active Carrier" },
			{ "mesh.clear_carrier", "Clear" },
			{ "mesh.overlap_prompt", "Hide Overlapping Glass" },
			{ "mesh.overlap_prompt.tip", "Hide overlapping transparent or glow layers at the same spot to prevent double reticles." },
			{ "optics.local_uv_mask", "Local UV Cutout" },
			{ "optics.local_uv_mask.tip", "Clips model glass meshes to a circular or rectangular mask in local UV space." },
			{ "optics.uv_diam", "Cutout Diameter" },
			{ "optics.uv_rect_size", "Cutout Width / Height" },
			{ "optics.uv_offset", "Cutout Offset" },
			{ "optics.legacy_2d", "Legacy 2D Overlay" },
			{ "optics.legacy_2d.tip", "Compatibility mode drawing a flat 2D screen overlay instead of a 3D lens." },
			{ "optics.legacy_circle", "Circular Mask" },
			{ "optics.legacy_size", "Overlay Size" },
			{ "optics.legacy_offset", "Overlay Offset" },
			{ "bore.quick_3d_label", "3D Pick:" },
			{ "bore.open_3d_flood", "Face Flood" },
			{ "bore.open_3d_bore", "Smart Bore" },
			{ "bore.open_3d_tri", "Tri Brush" },
			{ "bore.open_3d_island", "Sub-Part" },
			{ "bore.open_3d_mesh", "Whole Mesh" },
			{ "mesh.refresh", "Refresh" },
			{ "bore.workflow_hint", "Tip: Left-click blocking faces in 3D View to cull them, or click [Punch] in the mesh table below." },
			{ "bore.empty_rules", "No culling rules yet. Click [Punch] in the mesh table below or left-click parts in 3D View." },
			{ "mesh.submesh_header", "Bore & Sub-Part Culling" },
			{ "mesh.submesh_stats", "{0}/{1} tris culled" },
			{ "mesh.bore_enable", "Cylindrical Bore Cut" },
			{ "mesh.bore_sync", "Sync with 3D Lens" },
			{ "mesh.bore_scale", "Bore Scale" },
			{ "mesh.bore_radius", "Bore Radius" },
			{ "mesh.bore_axial_back", "Rear Depth" },
			{ "mesh.bore_axial_fwd", "Forward Depth" },
			{ "mesh.bore_normal", "Cap Normal Limit" },
			{ "bore.manual_tris_label", "Manual Faces (-/+)" },
			{ "bore.clear_manual_tris", "Clear" },
			{ "mesh.islands_label", "Connected Parts (Hover to Blink):" },
			{ "bore.restore_all_islands", "Restore All" },
			{ "bore.mesh_list_header", "Weapon Meshes (Hover to Blink)" },
			{ "mesh.filter", "Filter meshes..." },
			{ "mesh.only_center", "Near Sightline" },
			{ "mesh.hidden_count", "Hidden: {0}" },
			{ "mesh.col_path", "Mesh Path" },
			{ "mesh.col_info", "Tris | Radius" },
			{ "mesh.col_proc", "3D Lens" },
			{ "mesh.col_bore", "Bore" },
			{ "mesh.col_carrier", "Carrier" },
			{ "mesh.col_hide", "Hide" },
			{ "mesh.glass_badge", "[Glass]" },
			{ "mesh.unit_tris", "tris" },
			{ "mesh.snap_disc", "Snap" },
			{ "mesh.snap_disc.tip", "Hide this blocker/glass mesh and place a clean 3D lens disc at its center." },
			{ "mesh.punch_bore", "Punch" },
			{ "mesh.punch_bore.tip", "For one-piece merged scopes: keep the outer housing visible and punch out blocking faces along the sight bore." },
			{ "mesh.bore_active", "Active" },
			{ "bore.click_to_remove", "Bore active. Click to remove." },
			{ "mesh.set_carrier", "Use" },
			{ "mesh.is_carrier", "In Use" },
			{ "mesh.transform_header", "ADS Node Transforms (Advanced)" },
			{ "mesh.transform_hint", "Node path (e.g. P-Scope/LensCap)" },
			{ "mesh.transform_add", "+ Add" },
			{ "mesh.transform_node", "Node" },
			{ "mesh.transform_remove", "Remove" },
			{ "mesh.transform_pos", "Offset" },
			{ "mesh.transform_rot", "Rotation" },
			{ "mesh.transform_scale", "Scale" },
			{ "preview3d.header", "3D Optic Picker" },
			{ "preview3d.hint", "Left-click: Pick/Cull  |  Right-drag: Orbit  |  Middle/Shift+Right: Pan  |  Wheel: Zoom" },
			{ "preview3d.mode_face_flood", "Face Flood" },
			{ "preview3d.mode_smart_bore", "Smart Bore" },
			{ "preview3d.mode_tri_brush", "Tri Brush" },
			{ "preview3d.mode_island", "Sub-Part" },
			{ "preview3d.mode_mesh", "Whole Mesh" },
			{ "preview3d.mode_snap", "Snap Lens" },
			{ "preview3d.flood_crease", "Crease Angle" },
			{ "preview3d.brush_radius", "Brush Radius" },
			{ "preview3d.single_tri", "Single Tri" },
			{ "preview3d.brush_front_only", "Front-Facing Only" },
			{ "preview3d.smart_bore_snap", "Also Place 3D Lens" },
			{ "preview3d.view_iso", "Iso 45°" },
			{ "preview3d.view_rear", "Rear" },
			{ "preview3d.view_side", "Right Side" },
			{ "preview3d.view_front", "Front" },
			{ "preview3d.view_fit", "Reset" },
			{ "preview3d.only_optic", "Optic Only" },
			{ "preview3d.color_islands", "Color Parts" },
			{ "preview3d.show_culled", "Ghost Culled" },
			{ "preview3d.show_cone", "Lens & Cone" },
			{ "preview3d.undo", "Undo" },
			{ "preview3d.tip_visible", "Visible (Click to cull)" },
			{ "preview3d.tip_culled", "Culled (Click to restore)" },
			{ "preview3d.unit_sel", "sel" },
			{ "preview3d.cap_tag", "[Cap]" },
			{ "preview3d.act_hidden", "Hidden" },
			{ "preview3d.act_restored", "Restored" },
			{ "preview3d.act_snapped", "Snapped 3D Lens" },
			{ "preview3d.act_punched", "Bore Punched" },
			{ "preview3d.act_undone", "Undid last 3D edit" },
			{ "preview3d.empty", "No decodable 3D weapon meshes available." },
			{ "optics.mag_header", "Magnification & Reticle" },
			{ "optics.min_zoom", "Min Zoom" },
			{ "optics.max_zoom", "Max Zoom" },
			{ "optics.init_zoom", "Initial Zoom" },
			{ "optics.ffp", "Scale Reticle (FFP)" },
			{ "optics.ffp.tip", "First Focal Plane: reticle scales proportionally with zoom magnification." },
			{ "optics.reticle_tex", "Reticle Texture" },
			{ "optics.reticle_hint", "Empty = Built-in Mil-Dot" },
			{ "optics.reticle_browse", "Browse" },
			{ "optics.reticle_filter", "Filter reticles..." },
			{ "optics.reticle_builtin", "(Built-in Mil-Dot)" },
			{ "optics.reticle_scale", "Reticle Scale" },
			{ "optics.reticle_offset", "Reticle Offset" },
			{ "optics.parallax_header", "Eyebox, Parallax & Lens" },
			{ "optics.lens_radius_uv", "Lens UV Radius" },
			{ "optics.lens_radius_uv.tip", "Screen-height reference radius shared by reticle scaling, eyebox shadow, and rim vignette." },
			{ "optics.exit_pupil", "Exit Pupil" },
			{ "optics.exit_pupil.tip", "Larger values widen the clear viewing zone and reduce black eyebox shadow." },
			{ "optics.edge_softness", "Edge Softness" },
			{ "optics.edge_softness.tip", "Higher values create a softer shadow gradient at the eyebox boundary." },
			{ "optics.sway", "Parallax Sway" },
			{ "optics.sway.tip", "How strongly the eyebox shadow shifts during weapon sway and movement." },
			{ "optics.max_travel", "Max Shadow Shift" },
			{ "optics.vignette", "Rim Vignette" },
			{ "optics.distortion", "Lens Distortion" },
			{ "optics.distortion.tip", "Positive = barrel distortion, negative = pincushion distortion, 0 = flat." },
			{ "optics.ca_enable", "Chromatic Aberration" },
			{ "optics.ca_strength", "CA Strength" },
			{ "optics.vision_header", "Night Vision & Thermal" },
			{ "optics.nv_enable", "Enable Night Vision" },
			{ "optics.nv_gain", "NV Gain" },
			{ "optics.thermal_enable", "Enable Thermal Mode" },
			{ "optics.thermal_enable.tip", "Adds thermal imaging to this optic slot's vision cycle (Off -> NV -> Thermal)." },
			{ "optics.thermal_default_on", "Thermal On by Default" },
			{ "optics.thermal_palette", "Palette" },
			{ "optics.thermal_palette.white_hot", "White-Hot" },
			{ "optics.thermal_palette.black_hot", "Black-Hot" },
			{ "optics.thermal_palette.ironbow", "Ironbow" },
			{ "optics.thermal_palette.green_phosphor", "Green Phosphor" },
			{ "optics.thermal_palette.arctic_predator", "Arctic" },
			{ "optics.thermal_grid", "Sensor Grid" },
			{ "optics.thermal_grid.native", "Native" },
			{ "optics.thermal_grid.640", "640x480 (HD)" },
			{ "optics.thermal_grid.320", "320x240 (SD)" },
			{ "optics.thermal_contrast", "Contrast" },
			{ "optics.thermal_noise", "Sensor Noise" },
			{ "optics.thermal_halo", "Thermal Halo" },
			{ "optics.thermal_sharpness", "Edge Sharpness" },
			{ "optics.thermal_cooling", "Corpse Cooling" },
			{ "optics.thermal_outline", "Target Outline" },
			{ "optics.thermal_outline.tip", "Inner contour highlight around warm targets (0 = pure natural thermal look)." },
			{ "optics.thermal_nuc", "NUC Shutter Freeze" },
			{ "optics.thermal_nuc.tip", "Simulates periodic thermal sensor shutter calibration freeze." },
			{ "optics.thermal_preview_on", "Thermal Preview: ON" },
			{ "optics.thermal_preview_off", "Thermal Preview: OFF" },
			{ "optics.thermal_live_status", "Tracked: {0} | Drawn: {1}" },
			{ "optics.timing_header", "ADS Transition Timing" },
			{ "optics.enter_delay", "Enter Delay" },
			{ "optics.enter_delay.tip", "Delay after entering sights before the scope lens activates." },
			{ "optics.enter_fade", "Enter Fade" },
			{ "optics.exit_fade", "Exit Fade" },
			{ "optics.bolt_pause", "Pause During Bolt Cycle" },
			{ "stance.geo_header", "Cant & Eyebox Gate" },
			{ "stance.geo_enable", "Auto-Disable Off-Axis" },
			{ "stance.geo_enable.tip", "Restores normal meshes when the weapon rolls or shifts out of this optic's sightline." },
			{ "stance.live_status", "Roll: {0}° | Off-Axis: {1}°" },
			{ "stance.state_blocked", "LOCKED" },
			{ "stance.state_aligned", "ALIGNED" },
			{ "stance.base_roll", "Baseline Roll" },
			{ "stance.capture_roll", "Capture" },
			{ "stance.max_roll", "Roll Limit" },
			{ "stance.max_offaxis", "Angle Limit" },
			{ "stance.eyebox_gate", "3D Eyebox Auto-Gate" },
			{ "stance.eyebox_gate.tip", "Checks whether the ADS sightline passes through this optic's 3D lens cylinder (for top sights and flip magnifiers)." },
			{ "stance.eyebox_scale", "Gate Radius Scale" },
			{ "variant.header", "Weapon & Mod Matching" },
			{ "variant.restrict_weapon", "Current Weapon Only" },
			{ "variant.restrict_weapon.tip", "Only apply this optic patch when installed on this specific weapon." },
			{ "variant.req_mods_hint", "Also require co-attached mods (e.g. Riser / Mount):" },
			{ "stance.kw_header", "Keyword & Anim Conditions" },
			{ "stance.req_kw", "Required Keyword" },
			{ "stance.req_kw_hint", "Optional EditorID (e.g. Magnifier ON)" },
			{ "stance.req_anim_var", "AnimGraph Bool" },
			{ "stance.req_anim_var_hint", "Optional animation variable" },
			{ "stance.expected_true", "Must Be True" },
			{ "stance.forbid_kw_hint", "Excluded Keyword (e.g. Side-Aim / Off)" },
			{ "stance.forbid_add", "+ Add" },
			{ "settings.general_header", "Language & Hotkeys" },
			{ "settings.language", "Language" },
			{ "settings.lang_auto", "Auto ({0})" },
			{ "settings.font_warning", "Some glyphs for this language are missing from system fonts. Install the Windows language pack or place a font in Data/F4SE/Plugins/FTS/Fonts/." },
			{ "settings.menu_key", "Workbench Key" },
			{ "settings.nv_mod_key", "Vision Modifier" },
			{ "settings.nv_key", "Vision Toggle Key" },
			{ "settings.thermal_pal_mod_key", "Palette Modifier" },
			{ "settings.thermal_pal_key", "Palette Key" },
			{ "settings.key_none", "None" },
			{ "settings.workbench_header", "Workbench Preferences" },
			{ "settings.auto_force_ads", "Auto ADS on Open" },
			{ "settings.open_3d_default", "Auto-Open 3D View" },
			{ "settings.open_3d_default.tip", "Automatically show the dockable 3D Optic Picker when opening the Workbench." },
			{ "settings.render_header", "Rendering Compatibility" },
			{ "settings.render_before_ui", "Render Scope Before HUD" },
			{ "settings.render_before_ui.tip", "Recommended. Keeps HUD elements and subtitles above the scope lens." },
			{ "settings.render_mods", "Render Mods" },
			{ "settings.state_on", "ON" },
			{ "settings.state_off", "OFF" },
			{ "msg.saved", "Saved: {0}" },
			{ "msg.global_saved", "Global settings saved." },
			{ "msg.mesh_action_applied", "Mesh edit applied." },
			{ "msg.operation_failed", "File operation failed." },
			{ "msg.save_failed", "Save failed. Check F4SE log." },
			{ "msg.reverted", "Reverted changes." },
			{ "msg.deleted", "Deleted saved patch." }
		};
	}

	bool LocalizationManager::MergeLanguageFileInto(std::string_view langCode, StringMap& target)
	{
		const auto jsonPath = std::filesystem::path{ kLanguagesDir } / (std::string(langCode) + ".json");
		std::error_code ec;
		if (!std::filesystem::exists(jsonPath, ec)) {
			return false;
		}
		std::ifstream in(jsonPath, std::ios::binary);
		if (!in) {
			return false;
		}
		const auto parsed = nlohmann::json::parse(in, nullptr, false);
		if (parsed.is_discarded() || !parsed.is_object()) {
			return false;
		}

		const nlohmann::json* table = &parsed;
		if (parsed.contains("strings") && parsed["strings"].is_object()) {
			table = &parsed["strings"];
		}

		bool loadedAny = false;
		for (auto it = table->begin(); it != table->end(); ++it) {
			if (it.value().is_string()) {
				target[it.key()] = it.value().get<std::string>();
				loadedAny = true;
			}
		}
		return loadedAny;
	}

	bool LocalizationManager::LoadLanguage(std::string_view configuredSetting)
	{
		std::unique_lock lock(m_mutex);

		const std::string prevEffective = m_effectiveLang;
		m_configuredLang = configuredSetting.empty()
			? std::string(Foundation::kAutoLanguageCode)
			: std::string(configuredSetting);

		m_effectiveLang = std::string(
			Foundation::ResolveEffectiveLanguage(m_configuredLang, m_detectedSystemLang));

		// Build a fresh immutable table and retire the previous one so any const char* already returned by Tr()
		// stays valid even if another thread is concurrently rendering ImGui frames.
		auto nextTable = std::make_shared<StringMap>(m_fallbackEn);
		(void)MergeLanguageFileInto("en", *nextTable);
		if (m_effectiveLang != "en") {
			(void)MergeLanguageFileInto(m_effectiveLang, *nextTable);
		}

		if (m_activeStrings) {
			m_retiredTables.push_back(std::move(m_activeStrings));
		}
		m_activeStrings = std::move(nextTable);

		return m_effectiveLang != prevEffective;
	}

	std::string LocalizationManager::GetConfiguredLanguage() const
	{
		std::shared_lock lock(m_mutex);
		return m_configuredLang;
	}

	std::string LocalizationManager::GetEffectiveLanguage() const
	{
		std::shared_lock lock(m_mutex);
		return m_effectiveLang;
	}

	std::string LocalizationManager::GetDetectedSystemLanguage() const
	{
		std::shared_lock lock(m_mutex);
		return m_detectedSystemLang;
	}

	Foundation::ScriptGroup LocalizationManager::GetEffectiveScriptGroup() const
	{
		std::shared_lock lock(m_mutex);
		if (const auto* desc = Foundation::FindLanguageDescriptor(m_effectiveLang)) {
			return desc->script;
		}
		return Foundation::ScriptGroup::kLatin;
	}

	const char* LocalizationManager::Tr(std::string_view key) const
	{
		if (key.empty()) {
			return "";
		}
		const std::string keyStr(key);
		{
			std::shared_lock lock(m_mutex);
			if (m_activeStrings) {
				if (const auto it = m_activeStrings->find(keyStr); it != m_activeStrings->end()) {
					return it->second.c_str();
				}
			}
			if (const auto it = m_fallbackEn.find(keyStr); it != m_fallbackEn.end()) {
				return it->second.c_str();
			}
			if (const auto it = m_missingKeyCache.find(keyStr); it != m_missingKeyCache.end()) {
				return it->second.c_str();
			}
		}
		std::unique_lock lock(m_mutex);
		auto [it, _] = m_missingKeyCache.emplace(keyStr, keyStr);
		return it->second.c_str();
	}

	std::string LocalizationManager::TrFormat(
		std::string_view key,
		std::string_view arg0,
		std::string_view arg1,
		std::string_view arg2) const
	{
		std::string out = Tr(key);
		ReplaceAll(out, "{0}", arg0);
		ReplaceAll(out, "{1}", arg1);
		ReplaceAll(out, "{2}", arg2);
		return out;
	}
}
