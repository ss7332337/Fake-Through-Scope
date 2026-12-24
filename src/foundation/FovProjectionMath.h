#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

namespace FTS::Foundation
{
	// Standard Fallout 4 authoring calibration baseline (16:9 viewport, 80-degree horizontal FPP/World FOV).
	inline constexpr float kReferenceFovDegrees = 80.0f;
	inline constexpr float kReferenceAspectRatio = 16.0f / 9.0f;
	inline constexpr float kReferenceVerticalHeightPx = 1080.0f;

	[[nodiscard]] inline float SanitizeFovDegrees(float fovDeg, float fallbackDeg = kReferenceFovDegrees) noexcept
	{
		if (!std::isfinite(fovDeg) || fovDeg < 10.0f || fovDeg > 170.0f) {
			return fallbackDeg;
		}
		return std::clamp(fovDeg, 15.0f, 165.0f);
	}

	[[nodiscard]] inline float SanitizeAspectRatio(float aspect, float fallbackAspect = kReferenceAspectRatio) noexcept
	{
		if (!std::isfinite(aspect) || aspect < 0.25f || aspect > 8.0f) {
			return fallbackAspect;
		}
		return aspect;
	}

	[[nodiscard]] inline float HalfFovTangentFromDegrees(float fovDeg) noexcept
	{
		const float safeDeg = SanitizeFovDegrees(fovDeg);
		return std::tan(safeDeg * (std::numbers::pi_v<float> / 360.0f));
	}

	[[nodiscard]] inline float DegreesFromHalfFovTangent(float tanHalfFov) noexcept
	{
		if (!std::isfinite(tanHalfFov) || tanHalfFov <= 1e-5f) {
			return kReferenceFovDegrees;
		}
		return std::clamp(
			std::atan(tanHalfFov) * (360.0f / std::numbers::pi_v<float>),
			15.0f,
			165.0f);
	}

	// Scale factor for a 3D weapon lens's vertical screen-height fraction (lensRadiusUV) relative to the
	// 80-deg 16:9 authoring baseline. Because Creation Engine is Hor+ (tanHalfV = tanHalfH / aspect),
	// a 3D weapon mesh occupies a vertical screen fraction proportional to (aspect / tan(FPP_FOV / 2)).
	[[nodiscard]] inline float Compute3DLensVerticalProjectionScale(
		float tanHalfFppH,
		float liveAspect) noexcept
	{
		const float safeTanFppH = (std::isfinite(tanHalfFppH) && tanHalfFppH > 1e-4f)
			? tanHalfFppH
			: HalfFovTangentFromDegrees(kReferenceFovDegrees);
		const float safeAspect = SanitizeAspectRatio(liveAspect);

		const float refTanFppV = HalfFovTangentFromDegrees(kReferenceFovDegrees) / kReferenceAspectRatio;
		const float liveTanFppV = safeTanFppH / safeAspect;
		return std::clamp(refTanFppV / std::max(liveTanFppV, 1e-4f), 0.15f, 4.0f);
	}

	// Computes the shader magnification factor `g_Zoom` so that an authored `zoom` setting produces
	// the exact same target size relative to the scope aperture across ALL firstPersonFOVs, ALL worldFOVs
	// (including live ZoomData.fovMult transitions), ALL resolutions, and ALL aspect ratios (16:9, 21:9, 32:9, 16:10):
	//
	// - For 3D lens modes (kWeaponCarrierMesh & kBuiltinHollowEyepiece):
	//  The 3D aperture on screen scales vertically as (aspect / tanHalfFppH), while background world objects
	//  in g_SceneCopyTex scale vertically as (aspect / tanHalfWorldH). Multiplying authoredZoom by
	//  (tanHalfWorldH / tanHalfFppH) cancels BOTH worldFOV and firstPersonFOV changes (and aspect already cancels),
	//  locking the target-to-aperture ratio invariant.
	//
	// - For Legacy 2D screen-fixed overlay mode (where the 2D aperture has a fixed vertical screen fraction size/1080):
	//  World objects scale vertically as (aspect / tanHalfWorldH), so multiplying authoredZoom by
	//  (liveTanWorldV / refTanWorldV) locks the target-to-2D-aperture ratio invariant across worldFOV & aspect ratio.
	[[nodiscard]] inline float ComputeFovCompensatedShaderZoom(
		float authoredZoom,
		float tanHalfWorldH,
		float tanHalfFppH,
		float liveAspect,
		bool isLegacy2DOverlay) noexcept
	{
		const float safeZoom = std::max(authoredZoom, 0.1f);
		const float safeTanWorldH = (std::isfinite(tanHalfWorldH) && tanHalfWorldH > 1e-4f)
			? tanHalfWorldH
			: HalfFovTangentFromDegrees(kReferenceFovDegrees);
		const float safeTanFppH = (std::isfinite(tanHalfFppH) && tanHalfFppH > 1e-4f)
			? tanHalfFppH
			: HalfFovTangentFromDegrees(kReferenceFovDegrees);
		const float safeAspect = SanitizeAspectRatio(liveAspect);

		if (isLegacy2DOverlay) {
			const float refTanWorldV = HalfFovTangentFromDegrees(kReferenceFovDegrees) / kReferenceAspectRatio;
			const float liveTanWorldV = safeTanWorldH / safeAspect;
			return std::clamp(safeZoom * (liveTanWorldV / std::max(refTanWorldV, 1e-4f)), 0.15f, 60.0f);
		}

		return std::clamp(safeZoom * (safeTanWorldH / std::max(safeTanFppH, 1e-4f)), 0.15f, 60.0f);
	}
}
