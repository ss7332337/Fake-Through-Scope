#pragma once

#include "foundation/ScopePoseMath.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace FTS::Foundation
{
	enum class ScopeAdsPhase : std::uint8_t
	{
		kHipfire = 0,
		kEntering = 1,
		kActive = 2,
		kExiting = 3
	};

	struct HysteresisLockConfig
	{
		bool enabled{ false };
		float baselineRollDegrees{ 0.0f };
		float maxRollDegrees{ 24.0f };
		float maxOffAxisDegrees{ 20.0f };
		bool checkOffAxis{ true };
		bool useEyeboxCylinder{ false };
		float ocularRadiusUnits{ 1.70f };
		float eyeboxSelectionScale{ 1.45f };
	};

	inline void ComputeEyeboxCylinderThresholds(
		float ocularRadiusUnits,
		float eyeboxSelectionScale,
		float& outEnterUnits,
		float& outExitUnits) noexcept
	{
		const float effR = std::clamp(ocularRadiusUnits, 1.05f, 4.50f);
		const float scale = std::clamp(eyeboxSelectionScale, 0.50f, 4.00f);
		outEnterUnits = std::max(0.85f, 0.82f * scale * effR);
		outExitUnits = std::max(outEnterUnits + 0.55f, 1.15f * scale * effR);
	}

	// Schmitt-trigger dual-threshold pose safety lock supporting both:
	// 1. Calibrated 3D eyebox cylinder radial miss distance (eye-relief invariant; handles 0-roll Top Piggyback RMR & bone-flip G33)
	// 2. Relative signed/unsigned weapon roll (|roll - baselineRoll|; supports both upright 0-deg and 45-deg canted FTS optics)
	[[nodiscard]] inline bool EvaluateChannelPoseLockWithHysteresis(
		float currentRollDegrees,
		bool isSignedRoll,
		float radialMissUnits,
		float currentOffAxisDegrees,
		bool wasLocked,
		const HysteresisLockConfig& cfg) noexcept
	{
		if (!cfg.enabled) {
			return false;
		}

		const float exitMaxRoll = std::clamp(cfg.maxRollDegrees, 5.0f, 85.0f);
		const float exitMaxOffAxis = std::clamp(cfg.maxOffAxisDegrees, 3.0f, 75.0f);
		const float deltaRoll = isSignedRoll
			? std::abs(WrapDegrees180(currentRollDegrees - cfg.baselineRollDegrees))
			: std::abs(std::abs(currentRollDegrees) - std::abs(cfg.baselineRollDegrees));

		float enterRadial = 0.0f;
		float exitRadial = 0.0f;
		if (cfg.useEyeboxCylinder) {
			ComputeEyeboxCylinderThresholds(cfg.ocularRadiusUnits, cfg.eyeboxSelectionScale, enterRadial, exitRadial);
		}

		if (!wasLocked) {
			const bool rollTripped = (deltaRoll > exitMaxRoll);
			bool lateralTripped = false;
			if (cfg.checkOffAxis) {
				lateralTripped = cfg.useEyeboxCylinder
					? (radialMissUnits > exitRadial)
					: (currentOffAxisDegrees > exitMaxOffAxis);
			}
			return rollTripped || lateralTripped;
		}

		const float enterMaxRoll = std::max(4.0f, exitMaxRoll - 3.0f);
		const float enterMaxOffAxis = std::max(3.0f, exitMaxOffAxis - 3.0f);

		const bool rollAligned = (deltaRoll <= enterMaxRoll);
		bool lateralAligned = true;
		if (cfg.checkOffAxis) {
			lateralAligned = cfg.useEyeboxCylinder
				? (radialMissUnits <= enterRadial)
				: (currentOffAxisDegrees <= enterMaxOffAxis);
		}
		return !(rollAligned && lateralAligned);
	}

	// Backward-compatible wrapper for callers & tests using unsigned roll + angular off-axis only.
	[[nodiscard]] inline bool EvaluateGeometricLockWithHysteresis(
		float currentRollDegrees,
		float currentOffAxisDegrees,
		bool wasLocked,
		const HysteresisLockConfig& cfg) noexcept
	{
		HysteresisLockConfig angularCfg = cfg;
		angularCfg.useEyeboxCylinder = false;
		return EvaluateChannelPoseLockWithHysteresis(
			currentRollDegrees,
			false,
			0.0f,
			currentOffAxisDegrees,
			wasLocked,
			angularCfg);
	}

	struct AdsTransitionTiming
	{
		std::uint32_t enterDelayMs{ 15 };
		std::uint32_t enterFadeMs{ 75 };
		std::uint32_t exitFadeMs{ 85 };
		float animGraphHoldGraceMs{ 35.0f };
	};

	struct AdsTransitionOutput
	{
		ScopeAdsPhase phase{ ScopeAdsPhase::kHipfire };
		float linearAlpha{ 0.0f };
		float smoothAlpha{ 0.0f };
		float eyeboxRadiusScale{ 1.0f };
		float swayVelocityDamping{ 1.0f };
		bool delaySatisfied{ false };
		bool shouldApplyMeshRules{ false };
		bool shouldRenderScope{ false };
	};

	// Continuous 4-state ADS optical transition controller (`Hipfire -> Entering -> Active -> Exiting`).
	// Guarantees reversible smooth alpha & exit-pupil ramps, filters 1-2 frame semi-auto GUN_STATE dropouts,
	// and keeps scope blocker/bore culling active through `kExiting` until the optical view fades to zero.
	class AdsTransitionController
	{
	public:
		void Reset() noexcept
		{
			m_phase = ScopeAdsPhase::kHipfire;
			m_alpha = 0.0f;
			m_enterElapsedMs = 0.0f;
			m_adsDropGraceRemainingMs = 0.0f;
			m_geoLocked = true;
		}

		[[nodiscard]] bool IsGeometricLocked() const noexcept { return m_geoLocked; }
		void SetGeometricLocked(bool locked) noexcept { m_geoLocked = locked; }
		[[nodiscard]] ScopeAdsPhase GetPhase() const noexcept { return m_phase; }
		[[nodiscard]] float GetLinearAlpha() const noexcept { return m_alpha; }

		[[nodiscard]] AdsTransitionOutput Step(
			float dtMs,
			bool rawGunStateADS,
			bool animGraphStillInIronSights,
			bool softGatesOpen,
			bool hardAbort,
			const AdsTransitionTiming& timing) noexcept
		{
			const float safeDt = std::clamp(std::isfinite(dtMs) ? dtMs : 16.67f, 0.1f, 120.0f);

			if (hardAbort) {
				m_phase = ScopeAdsPhase::kHipfire;
				m_alpha = 0.0f;
				m_enterElapsedMs = 0.0f;
				m_adsDropGraceRemainingMs = 0.0f;
				return BuildOutput(false);
			}

			// Filter transient 1-2 frame GUN_STATE flickers during rapid fire when the animation graph is still in iron sights.
			bool effectiveADS = rawGunStateADS;
			if (rawGunStateADS) {
				m_adsDropGraceRemainingMs = std::max(timing.animGraphHoldGraceMs, 0.0f);
			} else if (animGraphStillInIronSights && m_adsDropGraceRemainingMs > 0.0f && m_phase != ScopeAdsPhase::kHipfire) {
				m_adsDropGraceRemainingMs = std::max(0.0f, m_adsDropGraceRemainingMs - safeDt);
				effectiveADS = true;
			} else {
				m_adsDropGraceRemainingMs = 0.0f;
			}

			const bool wantScope = effectiveADS && softGatesOpen;
			const float delayTargetMs = static_cast<float>(timing.enterDelayMs);
			bool delaySatisfied = false;

			if (wantScope) {
				// If reversing from Exiting back into Entering while optical view is still partially visible,
				// skip re-waiting the initial enterDelayMs so rapid recoil/re-aim never stutters.
				if (m_alpha > 0.02f) {
					m_enterElapsedMs = std::max(m_enterElapsedMs, delayTargetMs);
				} else {
					m_enterElapsedMs += safeDt;
				}

				delaySatisfied = (m_enterElapsedMs >= delayTargetMs);
				if (delaySatisfied) {
					if (timing.enterFadeMs == 0) {
						m_alpha = 1.0f;
					} else {
						m_alpha = std::min(1.0f, m_alpha + safeDt / static_cast<float>(timing.enterFadeMs));
					}
					m_phase = (m_alpha >= 0.999f) ? ScopeAdsPhase::kActive : ScopeAdsPhase::kEntering;
				} else if (m_alpha > 1e-4f) {
					// Waiting delay while still holding residual alpha (rare): decay cleanly
					const float exitStep = (timing.exitFadeMs == 0) ? 1.0f : (safeDt / static_cast<float>(timing.exitFadeMs));
					m_alpha = std::max(0.0f, m_alpha - exitStep);
					m_phase = (m_alpha > 1e-4f) ? ScopeAdsPhase::kExiting : ScopeAdsPhase::kHipfire;
				} else {
					m_alpha = 0.0f;
					m_phase = ScopeAdsPhase::kHipfire;
				}
			} else {
				m_enterElapsedMs = 0.0f;
				delaySatisfied = false;

				if (m_alpha > 1e-4f) {
					if (timing.exitFadeMs == 0) {
						m_alpha = 0.0f;
					} else {
						m_alpha = std::max(0.0f, m_alpha - safeDt / static_cast<float>(timing.exitFadeMs));
					}
					m_phase = (m_alpha > 1e-4f) ? ScopeAdsPhase::kExiting : ScopeAdsPhase::kHipfire;
				} else {
					m_alpha = 0.0f;
					m_phase = ScopeAdsPhase::kHipfire;
				}

				// Reset geometric lock whenever fully returned to Hipfire so subsequent ADS raises ("re-aiming")
				// always wait for the tight inner eyebox entry cone instead of prematurely culling exterior scope parts mid-raise.
				if (!effectiveADS && m_phase == ScopeAdsPhase::kHipfire) {
					m_geoLocked = true;
				}
			}

			return BuildOutput(delaySatisfied);
		}

	private:
		[[nodiscard]] AdsTransitionOutput BuildOutput(bool delaySatisfied) const noexcept
		{
			const float clamped = std::clamp(m_alpha, 0.0f, 1.0f);
			const float smooth = clamped * clamped * (3.0f - 2.0f * clamped);

			AdsTransitionOutput out{};
			out.phase = m_phase;
			out.linearAlpha = clamped;
			out.smoothAlpha = smooth;
			// Expand exit pupil smoothly from 0.28 -> 1.00 during eye-relief entry, and contract on exit
			out.eyeboxRadiusScale = 0.28f + 0.72f * smooth;
			// Dampen weapon-raise velocity spike during Entering so lifting the rifle doesn't slam eyebox shadow to maxTravel
			out.swayVelocityDamping = smooth * smooth;
			out.delaySatisfied = delaySatisfied;
			out.shouldApplyMeshRules = (m_phase != ScopeAdsPhase::kHipfire);
			out.shouldRenderScope = (m_phase != ScopeAdsPhase::kHipfire) && (smooth > 1e-3f);
			return out;
		}

		ScopeAdsPhase m_phase{ ScopeAdsPhase::kHipfire };
		float m_alpha{ 0.0f };
		float m_enterElapsedMs{ 0.0f };
		float m_adsDropGraceRemainingMs{ 0.0f };
		bool m_geoLocked{ true };
	};

	// Computes smooth ADS ZoomData.cameraOffset interpolation weight in [0, 1] so the virtual camera origin
	// tracks the engine's actual iron-sights raise/lower blend curve instead of teleporting on frame 1.
	[[nodiscard]] inline float StepCameraOffsetBlendWeight(
		float previousWeight,
		float dtMs,
		bool adsIntent,
		bool forceImmediate,
		float fovAdjustCurrent,
		float referenceAdsFovAdjust) noexcept
	{
		if (forceImmediate) {
			return adsIntent ? 1.0f : 0.0f;
		}

		// 1. When ZoomData applies a measurable FOV delta (fovMult != 1.0), PlayerCamera::fovAdjustCurrent
		//  is updated by FirstPersonState along the exact native iron-sights curve during BOTH enter and exit.
		if (std::isfinite(fovAdjustCurrent) && std::isfinite(referenceAdsFovAdjust) &&
			std::abs(referenceAdsFovAdjust) >= 0.35f) {
			const float ratio = fovAdjustCurrent / referenceAdsFovAdjust;
			if (std::isfinite(ratio) && ratio >= -0.05f && ratio <= 1.25f) {
				return std::clamp(ratio, 0.0f, 1.0f);
			}
		}

		// 2. Smooth slew fallback (covers fovMult == 1.0 red-dot/holo sights where fovAdjust stays 0).
		const float safeDt = std::clamp(std::isfinite(dtMs) ? dtMs : 16.67f, 0.1f, 120.0f);
		const float prev = std::clamp(std::isfinite(previousWeight) ? previousWeight : 0.0f, 0.0f, 1.0f);
		constexpr float kBlendDurationMs = 175.0f;
		const float maxStep = safeDt / kBlendDurationMs;
		if (adsIntent) {
			return std::min(1.0f, prev + maxStep);
		}
		return std::max(0.0f, prev - maxStep);
	}
}
