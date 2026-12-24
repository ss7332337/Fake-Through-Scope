#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace FTS::Foundation
{
	struct Vec3
	{
		float x{ 0.0f };
		float y{ 0.0f };
		float z{ 0.0f };

		[[nodiscard]] constexpr Vec3 operator+(const Vec3& r) const noexcept { return { x + r.x, y + r.y, z + r.z }; }
		[[nodiscard]] constexpr Vec3 operator-(const Vec3& r) const noexcept { return { x - r.x, y - r.y, z - r.z }; }
		[[nodiscard]] constexpr Vec3 operator*(float s) const noexcept { return { x * s, y * s, z * s }; }
	};

	[[nodiscard]] constexpr float Dot(const Vec3& a, const Vec3& b) noexcept
	{
		return a.x * b.x + a.y * b.y + a.z * b.z;
	}

	[[nodiscard]] constexpr Vec3 Cross(const Vec3& a, const Vec3& b) noexcept
	{
		return {
			a.y * b.z - a.z * b.y,
			a.z * b.x - a.x * b.z,
			a.x * b.y - a.y * b.x
		};
	}

	[[nodiscard]] inline float Length(const Vec3& v) noexcept
	{
		return std::sqrt(Dot(v, v));
	}

	[[nodiscard]] inline Vec3 Normalize(const Vec3& v) noexcept
	{
		const float len = Length(v);
		return len > 1e-6f ? Vec3{ v.x / len, v.y / len, v.z / len } : Vec3{ 0.0f, 1.0f, 0.0f };
	}

	struct ScreenProjection
	{
		float u{ 0.5f };
		float v{ 0.5f };
		float viewDepth{ 1.0f };
		bool inFront{ true };
	};

	// Project a 3D world point into [0.1] screen UV using camera world position & camera basis vectors
	// Creation Engine / NiCamera convention: Right = +X, Forward = +Y, Up = +Z in camera local space.
	[[nodiscard]] inline ScreenProjection ProjectPointToScreenUV(
		const Vec3& camPos,
		const Vec3& camRight,
		const Vec3& camForward,
		const Vec3& camUp,
		const Vec3& targetPos,
		float horizontalFovDegrees,
		float aspectRatio) noexcept
	{
		const Vec3 rel = targetPos - camPos;
		const float vx = Dot(rel, camRight);
		const float vy = Dot(rel, camForward);
		const float vz = Dot(rel, camUp);

		ScreenProjection out{};
		out.viewDepth = vy;
		out.inFront = (vy > 0.05f);

		const float safeAspect = std::max(aspectRatio, 0.25f);
		const float hFovRad = std::clamp(horizontalFovDegrees, 5.0f, 170.0f) * (std::numbers::pi_v<float> / 180.0f);
		const float tanHalfH = std::tan(hFovRad * 0.5f);
		const float tanHalfV = tanHalfH / safeAspect;

		const float safeDepth = std::max(vy, 4.0f);
		const float ndcX = vx / (safeDepth * std::max(tanHalfH, 1e-4f));
		const float ndcY = vz / (safeDepth * std::max(tanHalfV, 1e-4f));

		out.u = ndcX * 0.5f + 0.5f;
		out.v = 0.5f - ndcY * 0.5f;
		return out;
	}

	// Geometric safety lock 1: Close-eye-relief-safe sightline off-axis angle (degrees).
	// Clamps longitudinal denominator to >= 14.0 game units so sniper scopes with negative ZoomData.offsetY
	// (where the rear ocular lens sits 0.4 units from — or slightly behind — the Camera bone) never suffer
	// 1/d angular blowup, while canted side-aim / flipped magnifiers / hipfire (6.20+ units off sightline) trip reliably.
	[[nodiscard]] inline float ComputeOffAxisAngleDegrees(
		const Vec3& camPos,
		const Vec3& camForward,
		const Vec3& scopeWorldPos) noexcept
	{
		const Vec3 rel = scopeWorldPos - camPos;
		const Vec3 fwd = Normalize(camForward);
		const float forwardDist = Dot(rel, fwd);
		const Vec3 radialVec = rel - fwd * forwardDist;
		const float radialDist = Length(radialVec);
		const float effectiveForwardDist = std::max(forwardDist, 14.0f);
		return std::atan2(radialDist, effectiveForwardDist) * (180.0f / std::numbers::pi_v<float>);
	}

	// Geometric safety lock 2: Weapon cant / roll angle (degrees) relative to camera up vector.
	// Detects 45-degree side-aim / tactical cant mods automatically even with zero configured keywords.
	[[nodiscard]] inline float ComputeWeaponRollDegrees(
		const Vec3& camRight,
		const Vec3& camUp,
		const Vec3& weaponUp) noexcept
	{
		const float upProj = Dot(Normalize(weaponUp), Normalize(camUp));
		const float rightProj = Dot(Normalize(weaponUp), Normalize(camRight));
		return std::abs(std::atan2(rightProj, upProj) * (180.0f / std::numbers::pi_v<float>));
	}

	// Bind-pose-invariant 3D weapon cant / roll detector across all three orthonormal weapon bone axes.
	// Creation Engine 1st-person Weapon bones may use +X, +Y, or +Z as barrel/up depending on skeleton rig;
	// upright ADS always aligns one transverse axis within ~0.8 deg of camUp, whereas 35.50 deg canted
	// side-aim tilts BOTH transverse axes to 35.45 deg (> maxRollDegrees = 24 deg).
	[[nodiscard]] inline float ComputeBindPoseInvariantRollDegrees(
		const Vec3& camRight,
		const Vec3& camUp,
		const Vec3& weaponAxis0,
		const Vec3& weaponAxis1,
		const Vec3& weaponAxis2) noexcept
	{
		const Vec3 r = Normalize(camRight);
		const Vec3 u = Normalize(camUp);
		const Vec3 axes[3] = { Normalize(weaponAxis0), Normalize(weaponAxis1), Normalize(weaponAxis2) };

		float minDegFromVertical = 45.0f;
		bool foundTransverse = false;
		for (const auto& ax : axes) {
			const float rx = Dot(ax, r);
			const float uy = Dot(ax, u);
			const float planeLen = std::sqrt(rx * rx + uy * uy);
			if (planeLen < 0.45f) {
				continue; // Barrel axis pointing along camera forward
			}
			foundTransverse = true;
			const float cosToUp = std::clamp(std::abs(uy) / planeLen, 0.0f, 1.0f);
			const float deg = std::acos(cosToUp) * (180.0f / std::numbers::pi_v<float>);
			minDegFromVertical = std::min(minDegFromVertical, deg);
		}
		return foundTransverse ? minDegFromVertical : 0.0f;
	}

	// Normalizes any angle in degrees into [-180, +180].
	[[nodiscard]] inline float WrapDegrees180(float deg) noexcept
	{
		if (!std::isfinite(deg)) {
			return 0.0f;
		}
		float wrapped = std::fmod(deg + 180.0f, 360.0f);
		if (wrapped < 0.0f) {
			wrapped += 360.0f;
		}
		return wrapped - 180.0f;
	}

	// Calibrates which signed local axis of `weaponNode` points toward `+camUp` when the weapon is near upright
	// (within ~25 deg of vertical), enabling clear signed roll in [-180, +180] across 45-deg canted stances.
	[[nodiscard]] inline bool TryCalibrateWeaponUpAxis(
		const Vec3& camForward,
		const Vec3& camUp,
		const Vec3& weaponAxis0,
		const Vec3& weaponAxis1,
		const Vec3& weaponAxis2,
		int& outUpAxisIdx,
		float& outUpAxisSign) noexcept
	{
		const Vec3 fwd = Normalize(camForward);
		const Vec3 up = Normalize(camUp);
		const Vec3 axes[3] = { Normalize(weaponAxis0), Normalize(weaponAxis1), Normalize(weaponAxis2) };

		int bestIdx = -1;
		float bestAbsUp = 0.0f;
		float bestSign = 1.0f;
		for (int i = 0; i < 3; ++i) {
			if (std::abs(Dot(axes[i], fwd)) > 0.72f) {
				continue; // Skip barrel axis
			}
			const float dUp = Dot(axes[i], up);
			const float absUp = std::abs(dUp);
			if (absUp > bestAbsUp) {
				bestAbsUp = absUp;
				bestIdx = i;
				bestSign = (dUp >= 0.0f) ? 1.0f : -1.0f;
			}
		}
		if (bestIdx < 0 || bestAbsUp < 0.90f) {
			return false;
		}
		outUpAxisIdx = bestIdx;
		outUpAxisSign = bestSign;
		return true;
	}

	// Computes signed weapon cant/roll angle in [-180, +180] degrees using a calibrated upright weapon axis:
	// 0 deg = upright, +45 deg = top tilted right (+camRight), -45 deg = top tilted left (-camRight).
	[[nodiscard]] inline float ComputeSignedWeaponRollFromUpAxis(
		const Vec3& camRight,
		const Vec3& camUp,
		const Vec3& calibratedWeaponUp) noexcept
	{
		const Vec3 u = Normalize(calibratedWeaponUp);
		const float rightProj = Dot(u, Normalize(camRight));
		const float upProj = Dot(u, Normalize(camUp));
		return std::atan2(rightProj, upProj) * (180.0f / std::numbers::pi_v<float>);
	}

	// Distance from a 3D mesh bound center to the camera center ray (used by Visual Mesh Picker to rank center blockers first).
	[[nodiscard]] inline float DistancePointToRay(
		const Vec3& rayOrigin,
		const Vec3& rayDirNormalized,
		const Vec3& point,
		float& outForwardDistance) noexcept
	{
		const Vec3 diff = point - rayOrigin;
		outForwardDistance = Dot(diff, rayDirNormalized);
		const Vec3 closest = rayOrigin + rayDirNormalized * outForwardDistance;
		return Length(point - closest);
	}

	// Preserves 0.10.3 legacy ZMove scale calculation without NaNs.
	[[nodiscard]] inline float ComputeLegacyZMoveFactor(
		const Vec3& weaponPos,
		const Vec3& rootPos,
		float baseWeaponPos,
		float movePercentage,
		bool enabled) noexcept
	{
		if (!enabled) {
			return 1.0f;
		}
		const float dist = 0.5f * Length(weaponPos - rootPos);
		const float baseSqrt = std::sqrt(std::max(baseWeaponPos, 0.0f));
		const float zMove = std::abs(baseSqrt - dist) + 1.0f;
		const float diff = (1.0f - movePercentage) + movePercentage / std::max(zMove, 1e-4f);
		return std::clamp(diff, 0.5f, 1.5f);
	}
}
