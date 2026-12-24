#pragma once

#include <algorithm>
#include <cmath>

namespace FTS::Foundation
{
	inline constexpr float kReferenceZoomFovDegrees = 90.0f;
	inline constexpr float kDefaultZoomRatioPerNotch = 1.20f;
	inline constexpr float kZoomThrowLeverTauSeconds = 0.055f;
	inline constexpr float kZoomFovSnapEpsilon = 0.015f;
	inline constexpr float kZoomTorqueDecayTauSeconds = 0.075f;

	[[nodiscard]] inline float FovFromMagnification(float mag) noexcept
	{
		const float safeMag = std::clamp(std::isfinite(mag) ? mag : 1.0f, 0.25f, 180.0f);
		return kReferenceZoomFovDegrees / safeMag;
	}

	[[nodiscard]] inline float MagnificationFromFov(float fov) noexcept
	{
		const float safeFov = std::clamp(std::isfinite(fov) ? fov : kReferenceZoomFovDegrees, 0.5f, 360.0f);
		return kReferenceZoomFovDegrees / safeFov;
	}

	// Steps target FOV logarithmically so each wheel notch / key press scales magnification
	// by a uniform perceptual factor across both 1x-2x LPVO and 6x-12x sniper ranges.
	[[nodiscard]] inline float StepLogarithmicZoomFov(
		float currentTargetFov,
		float stepNotches,
		float minFov,
		float maxFov,
		float ratioPerNotch = kDefaultZoomRatioPerNotch) noexcept
	{
		const float lo = std::max(std::min(minFov, maxFov), 0.5f);
		const float hi = std::max(std::max(minFov, maxFov), lo);
		const float baseFov = (std::isfinite(currentTargetFov) && currentTargetFov >= lo && currentTargetFov <= hi)
			? currentTargetFov
			: std::clamp(std::isfinite(currentTargetFov) ? currentTargetFov : hi, lo, hi);
		if (!std::isfinite(stepNotches) || std::abs(stepNotches) < 1e-4f) {
			return baseFov;
		}
		const float safeRatio = std::clamp(std::isfinite(ratioPerNotch) ? ratioPerNotch : kDefaultZoomRatioPerNotch, 1.02f, 2.0f);
		const float scale = std::pow(safeRatio, stepNotches);
		const float nextFov = std::clamp(baseFov / std::max(scale, 1e-4f), lo, hi);
		if (std::abs(nextFov - lo) <= 1e-3f) {
			return lo;
		}
		if (std::abs(nextFov - hi) <= 1e-3f) {
			return hi;
		}
		return nextFov;
	}

	[[nodiscard]] inline float StepLogarithmicMagnification(
		float currentTargetMag,
		float stepNotches,
		float minMag,
		float maxMag,
		float ratioPerNotch = kDefaultZoomRatioPerNotch) noexcept
	{
		const float lo = std::max(std::min(minMag, maxMag), 0.25f);
		const float hi = std::max(std::max(minMag, maxMag), lo);
		const float baseMag = (std::isfinite(currentTargetMag) && currentTargetMag >= lo && currentTargetMag <= hi)
			? currentTargetMag
			: std::clamp(std::isfinite(currentTargetMag) ? currentTargetMag : lo, lo, hi);
		if (!std::isfinite(stepNotches) || std::abs(stepNotches) < 1e-4f) {
			return baseMag;
		}
		const float minFov = FovFromMagnification(hi);
		const float maxFov = FovFromMagnification(lo);
		const float curFov = FovFromMagnification(baseMag);
		const float nextFov = StepLogarithmicZoomFov(curFov, stepNotches, minFov, maxFov, ratioPerNotch);
		const float nextMag = std::clamp(MagnificationFromFov(nextFov), lo, hi);
		if (std::abs(nextMag - lo) <= 1e-3f) {
			return lo;
		}
		if (std::abs(nextMag - hi) <= 1e-3f) {
			return hi;
		}
		return nextMag;
	}

	struct ZoomErgonomicsSample
	{
		float targetZoom{ 1.0f };
		float smoothedZoom{ 1.0f };
		float zoomRatio{ 1.0f };
		float throwTorqueLensFraction{ 0.0f };
	};

	struct ZoomEyeboxScaling
	{
		float effectivePupilScale{ 1.0f };
		float parallaxSensitivityScale{ 1.0f };
	};

	[[nodiscard]] inline ZoomEyeboxScaling EvaluateZoomEyeboxScaling(
		float zoomRatio,
		float lateralEyeLensFraction) noexcept
	{
		const float safeRatio = std::clamp(std::isfinite(zoomRatio) ? zoomRatio : 1.0f, 1.0f, 16.0f);
		const float safeLateral = (std::isfinite(lateralEyeLensFraction) && lateralEyeLensFraction > 0.0f)
			? lateralEyeLensFraction
			: 0.0f;

		// Preserve full edge-to-edge clarity when centered on-axis, while tightening off-axis
		// eyebox margin as exit pupil shrinks at higher magnification ratios.
		const float onAxisScale = 1.0f - 0.025f * std::clamp((safeRatio - 1.0f) / 8.0f, 0.0f, 1.0f);
		const float offAxisFloor = std::clamp(std::pow(1.0f / safeRatio, 0.18f), 0.76f, 1.0f);
		const float offAxisExcursion = std::clamp(safeLateral * 1.65f, 0.0f, 1.0f);

		ZoomEyeboxScaling out{};
		out.effectivePupilScale = onAxisScale + (offAxisFloor - onAxisScale) * offAxisExcursion;
		out.parallaxSensitivityScale = 1.0f + 0.08f * std::min(safeRatio - 1.0f, 5.0f);
		return out;
	}

	class ZoomThrowLeverTracker
	{
	public:
		void Reset() noexcept
		{
			m_smoothedFov = 0.0f;
			m_torqueImpulse = 0.0f;
			m_initialized = false;
		}

		void SnapToMagnification(float mag, float minMag, float maxMag) noexcept
		{
			const float lo = std::max(std::min(minMag, maxMag), 0.25f);
			const float hi = std::max(std::max(minMag, maxMag), lo);
			const float clamped = std::clamp(std::isfinite(mag) ? mag : lo, lo, hi);
			m_smoothedFov = FovFromMagnification(clamped);
			m_torqueImpulse = 0.0f;
			m_initialized = true;
		}

		[[nodiscard]] ZoomErgonomicsSample Step(
			float targetMag,
			float minMag,
			float maxMag,
			float dtSeconds) noexcept
		{
			const float lo = std::max(std::min(minMag, maxMag), 0.25f);
			const float hi = std::max(std::max(minMag, maxMag), lo);
			const float clampedTarget = std::clamp(std::isfinite(targetMag) ? targetMag : lo, lo, hi);
			const float minFov = FovFromMagnification(hi);
			const float maxFov = FovFromMagnification(lo);
			const float targetFov = std::clamp(FovFromMagnification(clampedTarget), minFov, maxFov);

			if (!m_initialized || !(m_smoothedFov > 0.0f) || !std::isfinite(m_smoothedFov) ||
				!std::isfinite(dtSeconds) || dtSeconds > 0.5f) {
				m_smoothedFov = targetFov;
				m_torqueImpulse = 0.0f;
				m_initialized = true;
			} else if (dtSeconds > 0.0f) {
				const float alpha = 1.0f - std::exp(-dtSeconds / kZoomThrowLeverTauSeconds);
				const float prevFov = m_smoothedFov;
				m_smoothedFov += (targetFov - m_smoothedFov) * alpha;
				const bool snapped = std::abs(targetFov - m_smoothedFov) < kZoomFovSnapEpsilon;
				if (snapped) {
					m_smoothedFov = targetFov;
				}

				const float logMagRate = -(m_smoothedFov - prevFov) /
					(std::max(m_smoothedFov, 1.0f) * std::max(dtSeconds, 0.001f));
				const float torqueTarget = std::clamp(logMagRate * 0.0045f, -0.020f, 0.020f);
				const float torqueDecay = std::exp(-dtSeconds / kZoomTorqueDecayTauSeconds);
				m_torqueImpulse = m_torqueImpulse * torqueDecay + torqueTarget * (1.0f - torqueDecay);
				if (snapped && std::abs(m_torqueImpulse) < 1e-4f) {
					m_torqueImpulse = 0.0f;
				}
			}

			const float smoothedZoom = (std::abs(targetFov - m_smoothedFov) < 1e-5f)
				? clampedTarget
				: std::clamp(MagnificationFromFov(m_smoothedFov), lo, hi);

			ZoomErgonomicsSample out{};
			out.targetZoom = clampedTarget;
			out.smoothedZoom = smoothedZoom;
			out.zoomRatio = std::clamp(smoothedZoom / std::max(lo, 0.5f), 1.0f, 16.0f);
			out.throwTorqueLensFraction = std::clamp(m_torqueImpulse * 2.2f, -0.045f, 0.045f);
			return out;
		}

		[[nodiscard]] float GetSmoothedFov() const noexcept { return m_smoothedFov; }

	private:
		float m_smoothedFov{ 0.0f };
		float m_torqueImpulse{ 0.0f };
		bool m_initialized{ false };
	};
}
