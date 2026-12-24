#include "foundation/ScopeConfigJson.h"

#include <cmath>
#include <limits>
#include <stdexcept>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <format>
#include <sstream>

namespace FTS::Foundation
{
	namespace
	{
		using json = nlohmann::json;

		std::string Trim(std::string_view sv)
		{
			std::size_t first = 0;
			while (first < sv.size() && std::isspace(static_cast<unsigned char>(sv[first]))) ++first;
			std::size_t last = sv.size();
			while (last > first && std::isspace(static_cast<unsigned char>(sv[last - 1]))) --last;
			return std::string(sv.substr(first, last - first));
		}

		float CheckedFloat(const json& value, const char* key)
		{
			const auto number = value.get<double>();
			if (!std::isfinite(number) || std::abs(number) > (std::numeric_limits<float>::max)()) {
				throw std::out_of_range(std::string(key) + " exceeds float range");
			}
			return static_cast<float>(number);
		}

		bool ReadFloat2Flexible(const json& obj, const char* key, std::array<float, 2>& out)
		{
			if (!obj.is_object() || !obj.contains(key)) {
				return false;
			}
			const auto& v = obj[key];
			if (v.is_object()) {
				if (v.contains("x") && v["x"].is_number()) out[0] = CheckedFloat(v["x"], key);
				if (v.contains("y") && v["y"].is_number()) out[1] = CheckedFloat(v["y"], key);
				return true;
			}
			if (v.is_array()) {
				// Old 0.10.3 bug sometimes serialized reticle_Offset as [[x, y]] nested array. Handle both [x,y] and [[x,y]].
				const json& arr = (v.size() == 1 && v[0].is_array()) ? v[0] : v;
				if (arr.size() >= 2 && arr[0].is_number() && arr[1].is_number()) {
					out[0] = CheckedFloat(arr[0], key);
					out[1] = CheckedFloat(arr[1], key);
					return true;
				}
			}
			return false;
		}

		bool ReadFloat3Flexible(const json& obj, const char* key, std::array<float, 3>& out)
		{
			if (!obj.is_object() || !obj.contains(key)) {
				return false;
			}
			const auto& v = obj[key];
			if (v.is_array() && v.size() >= 3 && v[0].is_number() && v[1].is_number() && v[2].is_number()) {
				out[0] = CheckedFloat(v[0], key);
				out[1] = CheckedFloat(v[1], key);
				out[2] = CheckedFloat(v[2], key);
				return true;
			}
			if (v.is_object()) {
				if (v.contains("x") && v["x"].is_number()) out[0] = CheckedFloat(v["x"], key);
				if (v.contains("y") && v["y"].is_number()) out[1] = CheckedFloat(v["y"], key);
				if (v.contains("z") && v["z"].is_number()) out[2] = CheckedFloat(v["z"], key);
				return true;
			}
			return false;
		}

		bool ReadFloat4Flexible(const json& obj, const char* key, std::array<float, 4>& out)
		{
			if (!obj.is_object() || !obj.contains(key)) {
				return false;
			}
			const auto& v = obj[key];
			if (v.is_object()) {
				if (v.contains("x") && v["x"].is_number()) out[0] = CheckedFloat(v["x"], key);
				if (v.contains("y") && v["y"].is_number()) out[1] = CheckedFloat(v["y"], key);
				if (v.contains("z") && v["z"].is_number()) out[2] = CheckedFloat(v["z"], key);
				if (v.contains("w") && v["w"].is_number()) out[3] = CheckedFloat(v["w"], key);
				return true;
			}
			if (v.is_array() && v.size() >= 4 &&
				v[0].is_number() && v[1].is_number() && v[2].is_number() && v[3].is_number()) {
				for (std::size_t i = 0; i < 4; ++i) out[i] = CheckedFloat(v[i], key);
				return true;
			}
			return false;
		}

		template <typename T>
		T ReadScalar(const json& obj, const char* key, T fallback)
		{
			if (!obj.is_object() || !obj.contains(key) || obj[key].is_null()) {
				return fallback;
			}
			const auto& v = obj[key];
			if constexpr (std::is_same_v<T, bool>) {
				if (v.is_boolean()) return v.get<bool>();
				if (v.is_number_integer()) return v.get<int>() != 0;
			} else if constexpr (std::is_integral_v<T>) {
				if (v.is_number_integer()) return static_cast<T>(v.get<std::int64_t>());
			} else if constexpr (std::is_floating_point_v<T>) {
				if (v.is_number()) return static_cast<T>(CheckedFloat(v, key));
			} else if constexpr (std::is_same_v<T, std::string>) {
				if (v.is_string()) return v.get<std::string>();
			}
			return fallback;
		}

		bool ReadFormIdentityJson(const json& j, FormIdentity& out)
		{
			if (!j.is_object()) {
				return false;
			}
			const std::string modName = ReadScalar<std::string>(j, "modFileName", {});
			if (modName.empty()) {
				return false;
			}

			std::uint32_t formId = 0;
			if (j.contains("localFormID")) {
				const auto& f = j["localFormID"];
				if (f.is_string()) {
					std::string hex = Trim(f.get<std::string>());
					if (hex.starts_with("0x") || hex.starts_with("0X")) {
						hex.erase(0, 2);
					}
					if (hex.empty() || hex.size() > 8) {
						return false;
					}
					const auto res = std::from_chars(hex.data(), hex.data() + hex.size(), formId, 16);
					if (res.ec != std::errc{} || res.ptr != hex.data() + hex.size()) {
						return false;
					}
				} else if (f.is_number_unsigned() || f.is_number_integer()) {
					const auto id = f.get<std::uint64_t>();
					if (id > 0x00FFFFFFu) return false;
					formId = static_cast<std::uint32_t>(id);
				}
			}

			FormIdentity candidate{ formId, modName };
			if (!candidate.Valid()) {
				return false;
			}
			out = std::move(candidate);
			return true;
		}

		json WriteFormIdentityJson(const FormIdentity& id)
		{
			return json{
				{ "localFormID", std::format("{:08X}", id.localFormID & 0x00FFFFFFu) },
				{ "modFileName", id.modFileName }
			};
		}

		int ParseComboKeyString(std::string s) noexcept
		{
			for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (s == "shift" || s == "lshift") return 160;
			if (s == "rshift") return 161;
			if (s == "ctrl" || s == "lctrl") return 162;
			if (s == "rctrl") return 163;
			if (s == "alt" || s == "lalt") return 164;
			if (s == "ralt") return 165;
			return -1;
		}

		ZoomOffsetMode ParseZoomOffsetMode(std::string s, ZoomOffsetMode fallback) noexcept
		{
			for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (s == "relativedelta" || s == "relative" || s == "delta") {
				return ZoomOffsetMode::kRelativeDelta;
			}
			if (s == "absolute" || s == "abs") {
				return ZoomOffsetMode::kAbsolute;
			}
			return fallback;
		}

		void ReadIndexListCompact(const json& obj, const char* key, std::vector<std::uint32_t>& out, std::uint32_t maxIndex = 2000000u)
		{
			out.clear();
			if (!obj.is_object() || !obj.contains(key) || !obj[key].is_array()) {
				return;
			}
			for (const auto& entry : obj[key]) {
				if (entry.is_number_unsigned() || entry.is_number_integer()) {
					const auto raw = entry.get<std::int64_t>();
					if (raw >= 0 && raw < static_cast<std::int64_t>(maxIndex)) {
						out.push_back(static_cast<std::uint32_t>(raw));
					}
				} else if (entry.is_array() && entry.size() >= 2 &&
				           (entry[0].is_number_unsigned() || entry[0].is_number_integer()) &&
				           (entry[1].is_number_unsigned() || entry[1].is_number_integer())) {
					const auto lo = entry[0].get<std::int64_t>();
					const auto hi = entry[1].get<std::int64_t>();
					if (lo >= 0 && hi >= lo && hi < static_cast<std::int64_t>(maxIndex) && (hi - lo) <= 250000) {
						out.reserve(out.size() + static_cast<std::size_t>(hi - lo + 1));
						for (std::int64_t v = lo; v <= hi; ++v) {
							out.push_back(static_cast<std::uint32_t>(v));
						}
					}
				}
			}
			std::sort(out.begin(), out.end());
			out.erase(std::unique(out.begin(), out.end()), out.end());
		}

		json WriteIndexListCompact(const std::vector<std::uint32_t>& indices)
		{
			json arr = json::array();
			if (indices.empty()) {
				return arr;
			}
			std::vector<std::uint32_t> sorted = indices;
			std::sort(sorted.begin(), sorted.end());
			sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

			std::size_t i = 0;
			while (i < sorted.size()) {
				const std::uint32_t start = sorted[i];
				std::uint32_t end = start;
				while (i + 1 < sorted.size() && sorted[i + 1] == end + 1u) {
					++i;
					end = sorted[i];
				}
				if (end >= start + 2u) {
					arr.push_back(json::array({ start, end }));
				} else if (end == start + 1u) {
					arr.push_back(start);
					arr.push_back(end);
				} else {
					arr.push_back(start);
				}
				++i;
			}
			return arr;
		}

		void ReadChannelJsonFields(const json& obj, OpticChannelView ch, bool isPureLegacyV1)
		{
			// 1. Mesh Rules
			ch.meshRules.respectSTS = ReadScalar<bool>(obj, "UsingSTS", ch.meshRules.respectSTS);
			if (obj.contains("meshRules") && obj["meshRules"].is_object()) {
				const auto& mr = obj["meshRules"];
				ch.meshRules.carrierNodePath = ReadScalar<std::string>(mr, "carrierNodePath", {});
				ch.meshRules.anchorNodePath = ReadScalar<std::string>(mr, "anchorNodePath", {});
				ch.meshRules.respectSTS = ReadScalar<bool>(mr, "respectSTS", ch.meshRules.respectSTS);

				if (mr.contains("hideNodePaths") && mr["hideNodePaths"].is_array()) {
					for (const auto& p : mr["hideNodePaths"]) {
						if (p.is_string() && !p.get<std::string>().empty()) {
							ch.meshRules.hideNodePaths.push_back(p.get<std::string>());
						}
					}
				}

				if (mr.contains("transformOverrides") && mr["transformOverrides"].is_array()) {
					for (const auto& item : mr["transformOverrides"]) {
						if (!item.is_object()) continue;
						MeshTransformOverride ov{};
						ov.nodePath = ReadScalar<std::string>(item, "nodePath", {});
						if (ov.nodePath.empty()) continue;
						ReadFloat3Flexible(item, "deltaTranslate", ov.deltaTranslate);
						ReadFloat3Flexible(item, "deltaRotateDeg", ov.deltaRotateDeg);
						ov.scaleMultiplier = std::clamp(ReadScalar<float>(item, "scaleMultiplier", 1.0f), 0.01f, 20.0f);
						ch.meshRules.transformOverrides.push_back(std::move(ov));
					}
				}

				if (mr.contains("submeshCullRules") && mr["submeshCullRules"].is_array()) {
					for (const auto& item : mr["submeshCullRules"]) {
						if (!item.is_object()) continue;
						SubmeshCullRule rule{};
						rule.nodePath = ReadScalar<std::string>(item, "nodePath", {});
						if (rule.nodePath.empty()) continue;
						rule.enabled = ReadScalar<bool>(item, "enabled", true);
						rule.enableBoreCylinder = ReadScalar<bool>(item, "enableBoreCylinder", true);
						rule.syncWithBuiltinEyepiece = ReadScalar<bool>(item, "syncWithBuiltinEyepiece", true);
						ReadFloat3Flexible(item, "localCenter", rule.localCenter);
						ReadFloat3Flexible(item, "localAxis", rule.localAxis);
						rule.boreRadius = std::clamp(ReadScalar<float>(item, "boreRadius", 1.72f), 0.05f, 25.0f);
						rule.boreRadiusScale = std::clamp(ReadScalar<float>(item, "boreRadiusScale", 1.02f), 0.20f, 4.0f);
						rule.axialBack = std::clamp(ReadScalar<float>(item, "axialBack", 8.0f), 0.0f, 120.0f);
						rule.axialForward = std::clamp(ReadScalar<float>(item, "axialForward", 36.0f), 0.1f, 150.0f);
						rule.rimNormalThreshold = std::clamp(ReadScalar<float>(item, "rimNormalThreshold", 0.35f), 0.02f, 0.98f);
						if (item.contains("hiddenIslands") && item["hiddenIslands"].is_array()) {
							for (const auto& idVal : item["hiddenIslands"]) {
								if (idVal.is_number_unsigned() || idVal.is_number_integer()) {
									const auto raw = idVal.get<std::int64_t>();
									if (raw >= 0 && raw < 65536) {
										rule.hiddenIslands.push_back(static_cast<std::uint32_t>(raw));
									}
								}
							}
							std::sort(rule.hiddenIslands.begin(), rule.hiddenIslands.end());
							rule.hiddenIslands.erase(std::unique(rule.hiddenIslands.begin(), rule.hiddenIslands.end()), rule.hiddenIslands.end());
						}
						ReadIndexListCompact(item, "hiddenTriangles", rule.hiddenTriangles);
						ReadIndexListCompact(item, "protectedTriangles", rule.protectedTriangles);
						ch.meshRules.submeshCullRules.push_back(std::move(rule));
					}
				}

				if (mr.contains("builtinEyepiece") && mr["builtinEyepiece"].is_object()) {
					const auto& be = mr["builtinEyepiece"];
					ch.meshRules.builtinEyepiece.enabled = ReadScalar<bool>(be, "enabled", false);
					const bool defaultShowRing = ch.meshRules.builtinEyepiece.enabled;
					ch.meshRules.builtinEyepiece.showHousingRing = ReadScalar<bool>(be, "showHousingRing", defaultShowRing);
					ch.meshRules.builtinEyepiece.isRectangular = ReadScalar<bool>(be, "isRectangular", false);
					ch.meshRules.builtinEyepiece.attachNodePath = ReadScalar<std::string>(be, "attachNodePath", {});
					ReadFloat3Flexible(be, "localOffset", ch.meshRules.builtinEyepiece.localOffset);
					ReadFloat3Flexible(be, "localRotation", ch.meshRules.builtinEyepiece.localRotation);
					ch.meshRules.builtinEyepiece.innerRadius = std::max(0.1f, ReadScalar<float>(be, "innerRadius", 1.70f));
					const float rawInnerHeight = ReadScalar<float>(be, "innerHeight", 0.0f);
					ch.meshRules.builtinEyepiece.innerHeight = rawInnerHeight > 0.0f ? std::max(0.1f, rawInnerHeight) : 0.0f;
					ch.meshRules.builtinEyepiece.outerRadius = std::max(
						ch.meshRules.builtinEyepiece.innerRadius + 0.05f,
						ReadScalar<float>(be, "outerRadius", 1.75f));
					ch.meshRules.builtinEyepiece.tubeDepth = std::max(0.1f, ReadScalar<float>(be, "tubeDepth", 2.20f));
				}
			}

			// 2. Stance Rules
			if (obj.contains("stanceRules") && obj["stanceRules"].is_object()) {
				const auto& sr = obj["stanceRules"];
				ch.stanceRules.requireAnimFlavorKeyword = ReadScalar<std::string>(
					sr, "requireAnimFlavorKeyword", ch.stanceRules.requireAnimFlavorKeyword);
				ch.stanceRules.requireAnimGraphBoolVar = ReadScalar<std::string>(sr, "requireAnimGraphBoolVar", {});
				ch.stanceRules.requireAnimGraphBoolValue = ReadScalar<bool>(sr, "requireAnimGraphBoolValue", true);
				ch.stanceRules.enableGeometricSafetyLock = ReadScalar<bool>(sr, "enableGeometricSafetyLock", false);
				ch.stanceRules.baselineRollDegrees = std::clamp(ReadScalar<float>(sr, "baselineRollDegrees", 0.0f), -85.0f, 85.0f);
				ch.stanceRules.maxRollDegrees = std::clamp(ReadScalar<float>(sr, "maxRollDegrees", 24.0f), 5.0f, 85.0f);
				ch.stanceRules.maxOffAxisDegrees = std::clamp(ReadScalar<float>(sr, "maxOffAxisDegrees", 20.0f), 3.0f, 75.0f);
				ch.stanceRules.useEyeboxCylinderGate = ReadScalar<bool>(sr, "useEyeboxCylinderGate", false);
				ch.stanceRules.eyeboxSelectionScale = std::clamp(ReadScalar<float>(sr, "eyeboxSelectionScale", 1.45f), 0.50f, 4.00f);

				if (sr.contains("forbidPlayerKeywords") && sr["forbidPlayerKeywords"].is_array()) {
					for (const auto& kw : sr["forbidPlayerKeywords"]) {
						if (kw.is_string() && !kw.get<std::string>().empty()) {
							ch.stanceRules.forbidPlayerKeywords.push_back(kw.get<std::string>());
						}
					}
				}
				if (sr.contains("additionalWeaponKeywords") && sr["additionalWeaponKeywords"].is_array()) {
					ch.stanceRules.additionalWeaponKeywords.clear();
					for (const auto& kw : sr["additionalWeaponKeywords"]) {
						if (kw.is_string() && !kw.get<std::string>().empty()) {
							ch.stanceRules.additionalWeaponKeywords.push_back(kw.get<std::string>());
						}
					}
				}
			}

			// 3. Optics / ShaderData
			ch.optics.legacy2DMode = ReadScalar<bool>(obj, "LegacyMode", isPureLegacyV1);
			ch.optics.enterDelayMs = static_cast<std::uint32_t>(std::clamp(ReadScalar<int>(obj, "scopeFrame", 15), 0, 5000));
			ch.optics.reticleTexturePath = ReadScalar<std::string>(obj, "ReticleTexturePath", {});

			if (obj.contains("ShaderData") && obj["ShaderData"].is_object()) {
				const auto& sd = obj["ShaderData"];
				ch.optics.isCircle = ReadScalar<bool>(sd, "IsCircle", true);
				ch.optics.enableZMove = ReadScalar<bool>(sd, "EnableZMove", false);
				ch.optics.nightVisionCapable = ReadScalar<bool>(sd, "EnableNV", false);
				ch.optics.disableDuringBolt = ReadScalar<bool>(sd, "bBoltDisable", false);
				ch.optics.nvIntensity = ReadScalar<float>(sd, "nvIntensity", ReadScalar<float>(sd, "NVIntensity", 2.5f));
				ch.optics.baseWeaponPos = ReadScalar<float>(sd, "BaseWeaponPos", 0.0f);
				ch.optics.zMovePercentage = ReadScalar<float>(sd, "ZMovePercentage", 0.0f);
				ch.optics.camDepth = ReadScalar<float>(sd, "CamDepth", 1.0f);
				ch.optics.minZoom = std::max(0.25f, ReadScalar<float>(sd, "MinZoom", 1.5f));
				ch.optics.maxZoom = std::max(ch.optics.minZoom, ReadScalar<float>(sd, "MaxZoom", 4.0f));
				ch.optics.initialZoom = ch.optics.minZoom;
				ch.optics.reticleSize = std::max(0.1f, ReadScalar<float>(sd, "ReticleSize", 4.0f));
				ch.optics.fovAdjust = ReadScalar<float>(sd, "fovAdjust", 0.0f);

				ReadFloat2Flexible(sd, "PositionOffset", ch.optics.positionOffset);
				ReadFloat2Flexible(sd, "OriPositionOffset", ch.optics.oriPositionOffset);
				ReadFloat2Flexible(sd, "Size", ch.optics.size);
				ReadFloat2Flexible(sd, "OriSize", ch.optics.oriSize);
				ReadFloat4Flexible(sd, "rectSize", ch.optics.rectSize);
				ReadFloat2Flexible(sd, "reticle_Offset", ch.optics.reticleOffset);

				if (sd.contains("Parallax") && sd["Parallax"].is_object()) {
					const auto& p = sd["Parallax"];
					ch.optics.parallax.radius = ReadScalar<float>(p, "radius", 0.95f);
					ch.optics.parallax.relativeFogRadius = ReadScalar<float>(p, "relativeFogRadius", 0.25f);
					ch.optics.parallax.scopeSwayAmount = ReadScalar<float>(p, "scopeSwayAmount", 1.2f);
					ch.optics.parallax.maxTravel = ReadScalar<float>(p, "maxTravel", 1.5f);
				}
			}

			if (obj.contains("optics") && obj["optics"].is_object()) {
				const auto& op = obj["optics"];
				ch.optics.legacy2DMode = ReadScalar<bool>(op, "legacy2DMode", ch.optics.legacy2DMode);
				ch.optics.isCircle = ReadScalar<bool>(op, "isCircle", ch.optics.isCircle);
				ch.optics.useLocalUvMask = ReadScalar<bool>(op, "useLocalUvMask", ch.optics.useLocalUvMask);
				ch.optics.nightVisionCapable = ReadScalar<bool>(op, "nightVisionCapable", ch.optics.nightVisionCapable);
				ch.optics.disableDuringBolt = ReadScalar<bool>(op, "disableDuringBolt", ch.optics.disableDuringBolt);
				ch.optics.scaleReticleWithZoom = ReadScalar<bool>(op, "scaleReticleWithZoom", ch.optics.scaleReticleWithZoom);
				ch.optics.chromaticAberration = ReadScalar<bool>(op, "chromaticAberration", ch.optics.chromaticAberration);
				ch.optics.thermalCapable = ReadScalar<bool>(op, "thermalCapable", ch.optics.thermalCapable);
				ch.optics.thermalDefaultOn = ReadScalar<bool>(op, "thermalDefaultOn", ch.optics.thermalDefaultOn);
				ch.optics.thermalPalette = std::clamp(
					ReadScalar<int>(op, "thermalPalette", ch.optics.thermalPalette),
					0,
					OpticsSettings::kThermalPaletteCount - 1);
				ch.optics.thermalSensorGrid = std::clamp(
					ReadScalar<int>(op, "thermalSensorGrid", ch.optics.thermalSensorGrid),
					0,
					OpticsSettings::kThermalSensorGridCount - 1);
				ch.optics.thermalContrast = std::clamp(ReadScalar<float>(op, "thermalContrast", ch.optics.thermalContrast), 0.50f, 2.50f);
				ch.optics.thermalNoise = std::clamp(ReadScalar<float>(op, "thermalNoise", ch.optics.thermalNoise), 0.0f, 0.15f);
				ch.optics.thermalHalo = std::clamp(ReadScalar<float>(op, "thermalHalo", ch.optics.thermalHalo), 0.0f, 1.0f);
				ch.optics.thermalSharpness = std::clamp(ReadScalar<float>(op, "thermalSharpness", ch.optics.thermalSharpness), 0.0f, 1.0f);
				ch.optics.thermalCoolingSeconds = std::clamp(
					ReadScalar<float>(op, "thermalCoolingSeconds", ch.optics.thermalCoolingSeconds), 5.0f, 180.0f);
				ch.optics.thermalNucShutter = ReadScalar<bool>(op, "thermalNucShutter", ch.optics.thermalNucShutter);
				ch.optics.thermalOutlineStrength = std::clamp(
					ReadScalar<float>(op, "thermalOutlineStrength", ch.optics.thermalOutlineStrength), 0.0f, 1.0f);
				ch.optics.enterDelayMs = static_cast<std::uint32_t>(
					std::clamp(ReadScalar<int>(op, "enterDelayMs", static_cast<int>(ch.optics.enterDelayMs)), 0, 5000));
				ch.optics.enterFadeMs = static_cast<std::uint32_t>(
					std::clamp(ReadScalar<int>(op, "enterFadeMs", static_cast<int>(ch.optics.enterFadeMs)), 0, 2000));
				ch.optics.exitFadeMs = static_cast<std::uint32_t>(
					std::clamp(ReadScalar<int>(op, "exitFadeMs", static_cast<int>(ch.optics.exitFadeMs)), 0, 2000));
				ch.optics.minZoom = std::max(0.25f, ReadScalar<float>(op, "minZoom", ch.optics.minZoom));
				ch.optics.maxZoom = std::max(ch.optics.minZoom, ReadScalar<float>(op, "maxZoom", ch.optics.maxZoom));
				ch.optics.initialZoom = std::clamp(
					ReadScalar<float>(op, "initialZoom", ch.optics.minZoom), ch.optics.minZoom, ch.optics.maxZoom);
				ch.optics.reticleTexturePath = ReadScalar<std::string>(op, "reticleTexturePath", ch.optics.reticleTexturePath);
				ch.optics.reticleSize = std::max(0.1f, ReadScalar<float>(op, "reticleSize", ch.optics.reticleSize));
				ReadFloat2Flexible(op, "reticleOffset", ch.optics.reticleOffset);
				ch.optics.nvIntensity = ReadScalar<float>(op, "nvIntensity", ch.optics.nvIntensity);
				ch.optics.chromaticStrength = ReadScalar<float>(op, "chromaticStrength", ch.optics.chromaticStrength);
				ch.optics.sphericalDistortion = ReadScalar<float>(op, "sphericalDistortion", ch.optics.sphericalDistortion);
				ch.optics.vignetteStrength = ReadScalar<float>(op, "vignetteStrength", ch.optics.vignetteStrength);
				ch.optics.lensRadiusUV = std::clamp(ReadScalar<float>(op, "lensRadiusUV", ch.optics.lensRadiusUV), 0.03f, 0.65f);
				ch.optics.camDepth = ReadScalar<float>(op, "camDepth", ch.optics.camDepth);
				ch.optics.enableZMove = ReadScalar<bool>(op, "enableZMove", ch.optics.enableZMove);
				ch.optics.baseWeaponPos = ReadScalar<float>(op, "baseWeaponPos", ch.optics.baseWeaponPos);
				ch.optics.zMovePercentage = ReadScalar<float>(op, "zMovePercentage", ch.optics.zMovePercentage);
				ReadFloat2Flexible(op, "positionOffset", ch.optics.positionOffset);
				ReadFloat2Flexible(op, "size", ch.optics.size);
				ReadFloat4Flexible(op, "rectSize", ch.optics.rectSize);

				if (op.contains("parallax") && op["parallax"].is_object()) {
					const auto& p = op["parallax"];
					ch.optics.parallax.radius = ReadScalar<float>(p, "radius", ch.optics.parallax.radius);
					ch.optics.parallax.relativeFogRadius = ReadScalar<float>(p, "relativeFogRadius", ch.optics.parallax.relativeFogRadius);
					ch.optics.parallax.scopeSwayAmount = ReadScalar<float>(p, "scopeSwayAmount", ch.optics.parallax.scopeSwayAmount);
					ch.optics.parallax.maxTravel = ReadScalar<float>(p, "maxTravel", ch.optics.parallax.maxTravel);
				}
			}

			// 4. ZoomData
			if (obj.contains("ZoomDataOverwrite") && obj["ZoomDataOverwrite"].is_object()) {
				const auto& z = obj["ZoomDataOverwrite"];
				ch.zoomData.offsetX = ReadScalar<float>(z, "x", 0.0f);
				ch.zoomData.offsetY = ReadScalar<float>(z, "y", 0.0f);
				ch.zoomData.offsetZ = ReadScalar<float>(z, "z", 0.0f);
				ch.zoomData.fovMult = std::clamp(ReadScalar<float>(z, "fovMul", 1.0f), 0.05f, 5.0f);
				ch.zoomData.enableOverwrite = ReadScalar<bool>(
					z, "enableZoomDataOverwrite", ReadScalar<bool>(z, "enableZoomDateOverwrite", false));
			}
			if (obj.contains("zoomData") && obj["zoomData"].is_object()) {
				const auto& z = obj["zoomData"];
				ch.zoomData.enableOverwrite = ReadScalar<bool>(z, "enableOverwrite", ch.zoomData.enableOverwrite);
				ch.zoomData.suppressVanillaScopeMenu = ReadScalar<bool>(z, "suppressVanillaScopeMenu", true);
				ch.zoomData.offsetMode = ParseZoomOffsetMode(
					ReadScalar<std::string>(z, "offsetMode", {}),
					ch.zoomData.offsetMode);
				ch.zoomData.fovMult = std::clamp(ReadScalar<float>(z, "fovMult", ch.zoomData.fovMult), 0.05f, 5.0f);
				ch.zoomData.offsetX = ReadScalar<float>(z, "offsetX", ch.zoomData.offsetX);
				ch.zoomData.offsetY = ReadScalar<float>(z, "offsetY", ch.zoomData.offsetY);
				ch.zoomData.offsetZ = ReadScalar<float>(z, "offsetZ", ch.zoomData.offsetZ);
			}
		}

		void WriteChannelJsonFields(json& outObj, ConstOpticChannelView ch)
		{
			// Mesh rules
			json mr;
			mr["carrierNodePath"] = ch.meshRules.carrierNodePath;
			mr["anchorNodePath"] = ch.meshRules.anchorNodePath;
			mr["hideNodePaths"] = ch.meshRules.hideNodePaths;
			mr["respectSTS"] = ch.meshRules.respectSTS;

			json transforms = json::array();
			for (const auto& ov : ch.meshRules.transformOverrides) {
				transforms.push_back({
					{ "nodePath", ov.nodePath },
					{ "deltaTranslate", ov.deltaTranslate },
					{ "deltaRotateDeg", ov.deltaRotateDeg },
					{ "scaleMultiplier", ov.scaleMultiplier }
				});
			}
			mr["transformOverrides"] = std::move(transforms);

			if (!ch.meshRules.submeshCullRules.empty()) {
				json subCullArr = json::array();
				for (const auto& rule : ch.meshRules.submeshCullRules) {
					if (rule.nodePath.empty()) {
						continue;
					}
					json ruleObj{
						{ "nodePath", rule.nodePath },
						{ "enabled", rule.enabled },
						{ "enableBoreCylinder", rule.enableBoreCylinder },
						{ "syncWithBuiltinEyepiece", rule.syncWithBuiltinEyepiece },
						{ "localCenter", rule.localCenter },
						{ "localAxis", rule.localAxis },
						{ "boreRadius", rule.boreRadius },
						{ "boreRadiusScale", rule.boreRadiusScale },
						{ "axialBack", rule.axialBack },
						{ "axialForward", rule.axialForward },
						{ "rimNormalThreshold", rule.rimNormalThreshold },
						{ "hiddenIslands", rule.hiddenIslands }
					};
					if (!rule.hiddenTriangles.empty()) {
						ruleObj["hiddenTriangles"] = WriteIndexListCompact(rule.hiddenTriangles);
					}
					if (!rule.protectedTriangles.empty()) {
						ruleObj["protectedTriangles"] = WriteIndexListCompact(rule.protectedTriangles);
					}
					subCullArr.push_back(std::move(ruleObj));
				}
				if (!subCullArr.empty()) {
					mr["submeshCullRules"] = std::move(subCullArr);
				}
			}

			mr["builtinEyepiece"] = {
				{ "enabled", ch.meshRules.builtinEyepiece.enabled },
				{ "showHousingRing", ch.meshRules.builtinEyepiece.showHousingRing },
				{ "isRectangular", ch.meshRules.builtinEyepiece.isRectangular },
				{ "attachNodePath", ch.meshRules.builtinEyepiece.attachNodePath },
				{ "localOffset", ch.meshRules.builtinEyepiece.localOffset },
				{ "localRotation", ch.meshRules.builtinEyepiece.localRotation },
				{ "innerRadius", ch.meshRules.builtinEyepiece.innerRadius },
				{ "innerHeight", ch.meshRules.builtinEyepiece.innerHeight },
				{ "outerRadius", ch.meshRules.builtinEyepiece.outerRadius },
				{ "tubeDepth", ch.meshRules.builtinEyepiece.tubeDepth }
			};
			outObj["meshRules"] = std::move(mr);

			// Stance rules
			outObj["stanceRules"] = {
				{ "requireAnimFlavorKeyword", ch.stanceRules.requireAnimFlavorKeyword },
				{ "additionalWeaponKeywords", ch.stanceRules.additionalWeaponKeywords },
				{ "forbidPlayerKeywords", ch.stanceRules.forbidPlayerKeywords },
				{ "requireAnimGraphBoolVar", ch.stanceRules.requireAnimGraphBoolVar },
				{ "requireAnimGraphBoolValue", ch.stanceRules.requireAnimGraphBoolValue },
				{ "enableGeometricSafetyLock", ch.stanceRules.enableGeometricSafetyLock },
				{ "baselineRollDegrees", ch.stanceRules.baselineRollDegrees },
				{ "maxRollDegrees", ch.stanceRules.maxRollDegrees },
				{ "maxOffAxisDegrees", ch.stanceRules.maxOffAxisDegrees },
				{ "useEyeboxCylinderGate", ch.stanceRules.useEyeboxCylinderGate },
				{ "eyeboxSelectionScale", ch.stanceRules.eyeboxSelectionScale }
			};

			// Optics
			outObj["optics"] = {
				{ "legacy2DMode", ch.optics.legacy2DMode },
				{ "isCircle", ch.optics.isCircle },
				{ "useLocalUvMask", ch.optics.useLocalUvMask },
				{ "nightVisionCapable", ch.optics.nightVisionCapable },
				{ "disableDuringBolt", ch.optics.disableDuringBolt },
				{ "scaleReticleWithZoom", ch.optics.scaleReticleWithZoom },
				{ "chromaticAberration", ch.optics.chromaticAberration },
				{ "thermalCapable", ch.optics.thermalCapable },
				{ "thermalDefaultOn", ch.optics.thermalDefaultOn },
				{ "thermalPalette", ch.optics.thermalPalette },
				{ "thermalSensorGrid", ch.optics.thermalSensorGrid },
				{ "thermalContrast", ch.optics.thermalContrast },
				{ "thermalNoise", ch.optics.thermalNoise },
				{ "thermalHalo", ch.optics.thermalHalo },
				{ "thermalSharpness", ch.optics.thermalSharpness },
				{ "thermalCoolingSeconds", ch.optics.thermalCoolingSeconds },
				{ "thermalNucShutter", ch.optics.thermalNucShutter },
				{ "thermalOutlineStrength", ch.optics.thermalOutlineStrength },
				{ "enterDelayMs", ch.optics.enterDelayMs },
				{ "enterFadeMs", ch.optics.enterFadeMs },
				{ "exitFadeMs", ch.optics.exitFadeMs },
				{ "minZoom", ch.optics.minZoom },
				{ "maxZoom", ch.optics.maxZoom },
				{ "initialZoom", ch.optics.initialZoom },
				{ "reticleTexturePath", ch.optics.reticleTexturePath },
				{ "reticleSize", ch.optics.reticleSize },
				{ "reticleOffset", ch.optics.reticleOffset },
				{ "nvIntensity", ch.optics.nvIntensity },
				{ "chromaticStrength", ch.optics.chromaticStrength },
				{ "sphericalDistortion", ch.optics.sphericalDistortion },
				{ "vignetteStrength", ch.optics.vignetteStrength },
				{ "lensRadiusUV", ch.optics.lensRadiusUV },
				{ "camDepth", ch.optics.camDepth },
				{ "enableZMove", ch.optics.enableZMove },
				{ "baseWeaponPos", ch.optics.baseWeaponPos },
				{ "zMovePercentage", ch.optics.zMovePercentage },
				{ "positionOffset", ch.optics.positionOffset },
				{ "size", ch.optics.size },
				{ "rectSize", ch.optics.rectSize },
				{ "parallax", {
					{ "radius", ch.optics.parallax.radius },
					{ "relativeFogRadius", ch.optics.parallax.relativeFogRadius },
					{ "scopeSwayAmount", ch.optics.parallax.scopeSwayAmount },
					{ "maxTravel", ch.optics.parallax.maxTravel }
				} }
			};

			// ZoomData
			outObj["zoomData"] = {
				{ "enableOverwrite", ch.zoomData.enableOverwrite },
				{ "suppressVanillaScopeMenu", ch.zoomData.suppressVanillaScopeMenu },
				{ "offsetMode", ch.zoomData.offsetMode == ZoomOffsetMode::kRelativeDelta ? "relativeDelta" : "absolute" },
				{ "fovMult", ch.zoomData.fovMult },
				{ "offsetX", ch.zoomData.offsetX },
				{ "offsetY", ch.zoomData.offsetY },
				{ "offsetZ", ch.zoomData.offsetZ }
			};
		}
	}

	ParseResult ParseScopeConfigJson(std::string_view jsonText, ScopeConfig& outConfig) noexcept
	{
		try {
			const json root = json::parse(jsonText.begin(), jsonText.end(), nullptr, false);
			if (root.is_discarded() || !root.is_object()) {
				return { false, "Invalid JSON syntax or non-object root" };
			}

			ScopeConfig cfg{};
			cfg.schemaVersion = ReadScalar<int>(root, "Version", ReadScalar<int>(root, "schemaVersion", 1));
			cfg.displayName = ReadScalar<std::string>(root, "displayName", {});
			cfg.overrideTts = ReadScalar<bool>(root, "overrideTts", false);

			// 1. Modern v2 ESP-free identity (supports both `target` object and TTS-compatible top-level `weaponConfig`)
			if (root.contains("target")) {
				if (!ReadFormIdentityJson(root["target"], cfg.targetForm)) return { false, "Invalid target identity" };
			} else if (root.contains("weaponConfig")) {
				if (!ReadFormIdentityJson(root["weaponConfig"], cfg.targetForm)) return { false, "Invalid target identity" };
			} else if (root.contains("localFormID") && root.contains("modFileName")) {
				if (!ReadFormIdentityJson(root, cfg.targetForm)) return { false, "Invalid target identity" };
			}

			if (root.contains("match")) {
				const auto& m = root["match"];
				if (!m.is_object() || !cfg.targetForm.Valid()) return { false, "Invalid match or missing target" };
				if (m.contains("weapon") && !ReadFormIdentityJson(m["weapon"], cfg.match.weapon)) {
					return { false, "Invalid match.weapon" };
				}
				if (m.contains("requiredMods")) {
					if (!m["requiredMods"].is_array()) return { false, "Invalid match.requiredMods" };
					for (const auto& item : m["requiredMods"]) {
						FormIdentity modId{};
						if (!ReadFormIdentityJson(item, modId)) {
							return { false, std::format("Invalid match.requiredMods[{}]", cfg.match.requiredMods.size()) };
						}
						cfg.match.requiredMods.push_back(std::move(modId));
					}
				}
				if (!cfg.match.Valid()) return { false, "match.requiredMods requires match.weapon" };
			}

			// 2. Legacy v1 FTS_* keyword compatibility
			cfg.legacyKeywordEditorID = ReadScalar<std::string>(root, "keywordEditorID", {});
			const std::string legacyAnimFlavor = ReadScalar<std::string>(root, "AnimFlavorKeywordEditorID", {});
			if (!legacyAnimFlavor.empty() && legacyAnimFlavor != "FTS_NONE") {
				cfg.stanceRules.requireAnimFlavorKeyword = legacyAnimFlavor;
			}

			const std::string legacyAddKw = ReadScalar<std::string>(root, "AdditionalKeywords", {});
			if (!legacyAddKw.empty()) {
				std::stringstream ss(legacyAddKw);
				std::string token;
				while (std::getline(ss, token, ',')) {
					auto trimmed = Trim(token);
					if (!trimmed.empty()) {
						cfg.stanceRules.additionalWeaponKeywords.push_back(std::move(trimmed));
					}
				}
			}

			// 3.6. Channel 0 (Primary Optic) fields
			cfg.primaryChannelLabel = ReadScalar<std::string>(root, "primaryChannelLabel", {});
			const bool isPureLegacyV1 =
				!cfg.IsModernEspFree() &&
				!cfg.legacyKeywordEditorID.empty() &&
				!(root.contains("optics") && root["optics"].is_object());
			ReadChannelJsonFields(root, cfg.GetChannel(0), isPureLegacyV1);

			// 7. Optional secondary / combo optic channels (`extraChannels[]`)
			if (root.contains("extraChannels") && root["extraChannels"].is_array()) {
				for (const auto& chJson : root["extraChannels"]) {
					if (!chJson.is_object() || cfg.GetChannelCount() >= ScopeConfig::kMaxChannels) {
						continue;
					}
					OpticChannelConfig extra{};
					extra.label = ReadScalar<std::string>(chJson, "label", {});
					ReadChannelJsonFields(
						chJson,
						{ extra.meshRules, extra.stanceRules, extra.optics, extra.zoomData },
						false);
					cfg.extraChannels.push_back(std::move(extra));
				}
			}

			if (!cfg.IsModernEspFree() && !cfg.IsLegacyKeywordPatch()) {
				return { false, "Config has neither valid ESP-free target (modFileName + localFormID) nor legacy keywordEditorID" };
			}

			outConfig = std::move(cfg);
			return { true, {} };
		} catch (const std::exception& ex) {
			return { false, ex.what() };
		} catch (...) {
			return { false, "Unknown exception parsing ScopeConfig JSON" };
		}
	}

	std::string SerializeScopeConfigJson(const ScopeConfig& config)
	{
		json root = json::object();
		root["schemaVersion"] = config.IsModernEspFree() ? 2 : 1;
		if (!config.displayName.empty()) {
			root["displayName"] = config.displayName;
		}
		if (config.overrideTts) {
			root["overrideTts"] = true;
		}

		if (config.IsModernEspFree()) {
			root["target"] = WriteFormIdentityJson(config.targetForm);
			if (!config.match.Empty() && config.match.Valid()) {
				json m;
				m["weapon"] = WriteFormIdentityJson(config.match.weapon);
				m["requiredMods"] = json::array();
				for (const auto& mod : config.match.requiredMods) {
					m["requiredMods"].push_back(WriteFormIdentityJson(mod));
				}
				root["match"] = std::move(m);
			}
		}

		if (!config.legacyKeywordEditorID.empty()) {
			root["keywordEditorID"] = config.legacyKeywordEditorID;
		}

		if (!config.primaryChannelLabel.empty()) {
			root["primaryChannelLabel"] = config.primaryChannelLabel;
		}
		WriteChannelJsonFields(root, config.GetChannel(0));

		if (!config.extraChannels.empty()) {
			json extraArr = json::array();
			for (const auto& extra : config.extraChannels) {
				json chObj = json::object();
				if (!extra.label.empty()) {
					chObj["label"] = extra.label;
				}
				WriteChannelJsonFields(
					chObj,
					{ extra.meshRules, extra.stanceRules, extra.optics, extra.zoomData });
				extraArr.push_back(std::move(chObj));
			}
			root["extraChannels"] = std::move(extraArr);
		}

		return root.dump(2);
	}

	ParseResult ParseGlobalConfigJson(std::string_view jsonText, GlobalConfig& outConfig) noexcept
	{
		try {
			const json root = json::parse(jsonText.begin(), jsonText.end(), nullptr, false);
			if (root.is_discarded() || !root.is_object()) {
				return { false, "Invalid global config JSON" };
			}

			GlobalConfig cfg{};
			cfg.language = ReadScalar<std::string>(root, "language", "auto");
			cfg.guiKey = ReadScalar<int>(root, "guiKey", 117);
			cfg.nvKey = ReadScalar<int>(root, "NvKey", ReadScalar<int>(root, "nvKey", 78));
			cfg.thermalPaletteKey = ReadScalar<int>(root, "ThermalPaletteKey", ReadScalar<int>(root, "thermalPaletteKey", 66));
			cfg.enableRenderBeforeUI = ReadScalar<bool>(root, "EnableRenderBeforeUI", true);
			cfg.autoForceAdsInWorkbench = ReadScalar<bool>(root, "AutoForceAdsInWorkbench", false);
			cfg.open3DPreviewByDefault = ReadScalar<bool>(root, "Open3DPreviewByDefault", false);

			if (root.contains("ComboNVKey")) {
				if (root["ComboNVKey"].is_string()) {
					cfg.comboNVKey = ParseComboKeyString(root["ComboNVKey"].get<std::string>());
				} else if (root["ComboNVKey"].is_number_integer()) {
					cfg.comboNVKey = root["ComboNVKey"].get<int>();
				}
			}
			if (root.contains("ComboThermalPaletteKey")) {
				if (root["ComboThermalPaletteKey"].is_string()) {
					cfg.comboThermalPaletteKey = ParseComboKeyString(root["ComboThermalPaletteKey"].get<std::string>());
				} else if (root["ComboThermalPaletteKey"].is_number_integer()) {
					cfg.comboThermalPaletteKey = root["ComboThermalPaletteKey"].get<int>();
				}
			} else if (root.contains("comboThermalPaletteKey") && root["comboThermalPaletteKey"].is_number_integer()) {
				cfg.comboThermalPaletteKey = root["comboThermalPaletteKey"].get<int>();
			}

			if (root.contains("globalSideAimKeywords") && root["globalSideAimKeywords"].is_array()) {
				cfg.globalSideAimKeywords.clear();
				for (const auto& item : root["globalSideAimKeywords"]) {
					if (item.is_string() && !item.get<std::string>().empty()) {
						cfg.globalSideAimKeywords.push_back(item.get<std::string>());
					}
				}
			}

			outConfig = std::move(cfg);
			return { true, {} };
		} catch (const std::exception& ex) {
			return { false, ex.what() };
		} catch (...) {
			return { false, "Unknown error parsing FTSConfig.json" };
		}
	}

	std::string SerializeGlobalConfigJson(const GlobalConfig& config)
	{
		json root{
			{ "language", config.language },
			{ "guiKey", config.guiKey },
			{ "NvKey", config.nvKey },
			{ "ComboNVKey", config.comboNVKey },
			{ "ThermalPaletteKey", config.thermalPaletteKey },
			{ "ComboThermalPaletteKey", config.comboThermalPaletteKey },
			{ "EnableRenderBeforeUI", config.enableRenderBeforeUI },
			{ "AutoForceAdsInWorkbench", config.autoForceAdsInWorkbench },
			{ "Open3DPreviewByDefault", config.open3DPreviewByDefault },
			{ "globalSideAimKeywords", config.globalSideAimKeywords }
		};
		return root.dump(2);
	}
}
