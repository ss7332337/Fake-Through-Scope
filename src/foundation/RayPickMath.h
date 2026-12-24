#pragma once

#include "foundation/ScopePoseMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>

namespace FTS::Foundation
{
	struct OrbitCameraParams
	{
		Vec3 target{ 0.0f, 0.0f, 0.0f };
		// FO4 weapon space: +X = Right, +Y = Forward (muzzle), +Z = Up.
		// yawRad == 0, pitchRad == 0 places the camera behind -Y looking +Y straight into the rear eyepiece.
		float yawRad{ 0.68f };
		float pitchRad{ 0.30f };
		float distance{ 18.0f };
		float verticalFovDeg{ 38.0f };
		float aspectRatio{ 1.6f };
		float nearZ{ 0.15f };
		float farZ{ 500.0f };
	};

	struct OrbitCameraBasis
	{
		Vec3 eyePos{};
		Vec3 right{ 1.0f, 0.0f, 0.0f };
		Vec3 forward{ 0.0f, 1.0f, 0.0f };
		Vec3 up{ 0.0f, 0.0f, 1.0f };
		float tanHalfV{ 0.344f };
		float tanHalfH{ 0.551f };
	};

	[[nodiscard]] inline OrbitCameraBasis ComputeOrbitCameraBasis(const OrbitCameraParams& cam) noexcept
	{
		OrbitCameraBasis b{};
		const float clampedPitch = std::clamp(cam.pitchRad, -1.48f, 1.48f);
		const float safeDist = std::max(cam.distance, 0.25f);
		const float cp = std::cos(clampedPitch);
		const float sp = std::sin(clampedPitch);
		const float cy = std::cos(cam.yawRad);
		const float sy = std::sin(cam.yawRad);

		const Vec3 offsetDir{
			sy * cp,
			-cy * cp,
			sp
		};
		b.eyePos = cam.target + offsetDir * safeDist;
		b.forward = Normalize(cam.target - b.eyePos);

		const Vec3 worldUp{ 0.0f, 0.0f, 1.0f };
		Vec3 rightRaw = Cross(b.forward, worldUp);
		if (Dot(rightRaw, rightRaw) < 1e-6f) {
			rightRaw = { 1.0f, 0.0f, 0.0f };
		}
		b.right = Normalize(rightRaw);
		b.up = Normalize(Cross(b.right, b.forward));

		const float safeFov = std::clamp(cam.verticalFovDeg, 10.0f, 120.0f);
		const float safeAspect = std::clamp(cam.aspectRatio, 0.25f, 6.0f);
		b.tanHalfV = std::tan(safeFov * (std::numbers::pi_v<float> / 360.0f));
		b.tanHalfH = b.tanHalfV * safeAspect;
		return b;
	}

	// Builds a row-major 4x4 View*Proj matrix (row-vector convention `v_clip = [x,y,z,1] * VP`, matching D3D11 clip space z in [0, w]).
	[[nodiscard]] inline std::array<float, 16> BuildOrbitViewProjRowMajor(const OrbitCameraParams& cam) noexcept
	{
		const auto b = ComputeOrbitCameraBasis(cam);
		const float n = std::max(cam.nearZ, 0.02f);
		const float f = std::max(cam.farZ, n + 1.0f);

		// View space: x_v = dot(P - E, right), y_v = dot(P - E, up), z_v = dot(P - E, forward) (LH depth along +forward)
		const float tx = -Dot(b.eyePos, b.right);
		const float ty = -Dot(b.eyePos, b.up);
		const float tz = -Dot(b.eyePos, b.forward);

		const float sx = 1.0f / std::max(b.tanHalfH, 1e-5f);
		const float sy = 1.0f / std::max(b.tanHalfV, 1e-5f);
		const float q = f / (f - n);
		const float qn = -n * q;

		// Row-vector View matrix V (4x4) * Left-handed D3D Perspective P (4x4):
		// V = [ rx  ux  fx  0 ]  P = [ sx  0  0  0 ]
		//  [ ry  uy  fy  0 ]  [ 0  sy  0  0 ]
		//  [ rz  uz  fz  0 ]  [ 0  0  q  1 ]
		//  [ tx  ty  tz  1 ]  [ 0  0  qn  0 ]
		return {
			b.right.x * sx, b.up.x * sy, b.forward.x * q, b.forward.x,
			b.right.y * sx, b.up.y * sy, b.forward.y * q, b.forward.y,
			b.right.z * sx, b.up.z * sy, b.forward.z * q, b.forward.z,
			tx * sx,        ty * sy,     tz * q + qn,     tz
		};
	}

	struct PickRay3D
	{
		Vec3 origin{};
		Vec3 direction{ 0.0f, 1.0f, 0.0f };
	};

	// normU in [0, 1] (left -> right), normV in [0, 1] (top -> bottom)
	[[nodiscard]] inline PickRay3D UnprojectViewportToRay(
		const OrbitCameraParams& cam,
		float normU,
		float normV) noexcept
	{
		const auto b = ComputeOrbitCameraBasis(cam);
		const float ndcX = normU * 2.0f - 1.0f;
		const float ndcY = 1.0f - normV * 2.0f;

		PickRay3D ray{};
		ray.origin = b.eyePos;
		ray.direction = Normalize(
			b.forward +
			b.right * (ndcX * b.tanHalfH) +
			b.up * (ndcY * b.tanHalfV));
		return ray;
	}

	[[nodiscard]] inline bool ProjectPointToOrbitViewportUV(
		const OrbitCameraParams& cam,
		const Vec3& pt,
		float& outU,
		float& outV,
		float& outDepth) noexcept
	{
		const auto b = ComputeOrbitCameraBasis(cam);
		const Vec3 rel = pt - b.eyePos;
		const float z = Dot(rel, b.forward);
		outDepth = z;
		if (z <= std::max(cam.nearZ, 0.02f)) {
			return false;
		}
		const float ndcX = Dot(rel, b.right) / (z * std::max(b.tanHalfH, 1e-5f));
		const float ndcY = Dot(rel, b.up) / (z * std::max(b.tanHalfV, 1e-5f));
		outU = 0.5f + 0.5f * ndcX;
		outV = 0.5f - 0.5f * ndcY;
		return true;
	}

	[[nodiscard]] inline bool IntersectRaySphere(
		const Vec3& rayOrigin,
		const Vec3& rayDir,
		const Vec3& sphereCenter,
		float sphereRadius) noexcept
	{
		if (sphereRadius <= 0.0f) {
			return false;
		}
		const Vec3 oc = sphereCenter - rayOrigin;
		const float tProj = Dot(oc, rayDir);
		const float ocLenSq = Dot(oc, oc);
		const float rSq = sphereRadius * sphereRadius;
		if (ocLenSq <= rSq) {
			return true; // Ray starts inside bounding sphere
		}
		if (tProj < 0.0f) {
			return false;
		}
		const float perpDistSq = ocLenSq - tProj * tProj;
		return perpDistSq <= rSq;
	}

	// Two-sided Möller-Trumbore ray-triangle intersection (handles both CW and CCW winding so single-sided / inverted NIF meshes remain clickable).
	[[nodiscard]] inline bool IntersectRayTriangleTwoSided(
		const Vec3& rayOrigin,
		const Vec3& rayDir,
		const Vec3& v0,
		const Vec3& v1,
		const Vec3& v2,
		float& outDistance) noexcept
	{
		const Vec3 e1 = v1 - v0;
		const Vec3 e2 = v2 - v0;
		const Vec3 pvec = Cross(rayDir, e2);
		const float det = Dot(e1, pvec);
		if (std::abs(det) < 1e-7f) {
			return false;
		}

		const float invDet = 1.0f / det;
		const Vec3 tvec = rayOrigin - v0;
		const float u = Dot(tvec, pvec) * invDet;
		if (u < 0.0f || u > 1.0f) {
			return false;
		}

		const Vec3 qvec = Cross(tvec, e1);
		const float v = Dot(rayDir, qvec) * invDet;
		if (v < 0.0f || (u + v) > 1.0f) {
			return false;
		}

		const float t = Dot(e2, qvec) * invDet;
		if (t <= 1e-4f) {
			return false;
		}
		outDistance = t;
		return true;
	}

	struct PickableSubmeshView
	{
		std::span<const Vec3> worldPositions;
		std::span<const std::uint32_t> indices;
		std::span<const std::uint32_t> triangleToIslandId;
		std::span<const std::uint8_t> triangleCulledFlags; // optional: 1 if culled, 0 if visible
		Vec3 boundCenter{};
		float boundRadius{ 0.0f };
		bool entireMeshHidden{ false };
	};

	struct RayPickHit3D
	{
		bool hit{ false };
		std::uint32_t meshIndex{ 0 };
		std::uint32_t triangleIndex{ 0 };
		std::uint32_t islandId{ 0 };
		bool wasCulledPart{ false };
		float distance{ std::numeric_limits<float>::max() };
		Vec3 hitPoint{};
	};

	// Picks the closest triangle intersected by `ray` across all meshes in the 3D preview.
	// When `allowPickingCulledGhostParts` is false, hidden meshes and culled triangles are skipped so the ray clicks right through them
	// to inner baffles/lenses behind. When true, visible parts are prioritized unless a ghost part is clicked directly (or slightly closer).
	[[nodiscard]] inline RayPickHit3D PickClosestScopeTriangle(
		const PickRay3D& ray,
		std::span<const PickableSubmeshView> meshes,
		bool allowPickingCulledGhostParts,
		float minClipDist = 0.10f) noexcept
	{
		RayPickHit3D bestVisible{};
		RayPickHit3D bestGhost{};

		for (std::size_t m = 0; m < meshes.size(); ++m) {
			const auto& mesh = meshes[m];
			if (mesh.entireMeshHidden && !allowPickingCulledGhostParts) {
				continue;
			}
			if (mesh.boundRadius > 0.0f &&
				!IntersectRaySphere(ray.origin, ray.direction, mesh.boundCenter, mesh.boundRadius * 1.05f)) {
				continue;
			}

			const std::size_t numTris = mesh.indices.size() / 3u;
			for (std::size_t t = 0; t < numTris; ++t) {
				const bool triCulled = mesh.entireMeshHidden ||
					(t < mesh.triangleCulledFlags.size() && mesh.triangleCulledFlags[t] != 0u);
				if (triCulled && !allowPickingCulledGhostParts) {
					continue;
				}

				const std::uint32_t i0 = mesh.indices[t * 3u + 0];
				const std::uint32_t i1 = mesh.indices[t * 3u + 1];
				const std::uint32_t i2 = mesh.indices[t * 3u + 2];
				if (i0 >= mesh.worldPositions.size() ||
					i1 >= mesh.worldPositions.size() ||
					i2 >= mesh.worldPositions.size()) {
					continue;
				}

				float hitT = 0.0f;
				if (!IntersectRayTriangleTwoSided(
						ray.origin,
						ray.direction,
						mesh.worldPositions[i0],
						mesh.worldPositions[i1],
						mesh.worldPositions[i2],
						hitT) ||
					hitT < minClipDist) {
					continue;
				}

				auto& slot = triCulled ? bestGhost : bestVisible;
				if (hitT < slot.distance) {
					slot.hit = true;
					slot.meshIndex = static_cast<std::uint32_t>(m);
					slot.triangleIndex = static_cast<std::uint32_t>(t);
					slot.islandId = (t < mesh.triangleToIslandId.size()) ? mesh.triangleToIslandId[t] : 0u;
					slot.wasCulledPart = triCulled;
					slot.distance = hitT;
					slot.hitPoint = ray.origin + ray.direction * hitT;
				}
			}
		}

		// If ghost X-ray picking is enabled and a ghost part lies in front of visible geometry (or no visible geometry was hit),
		// return the ghost hit so the user can click red translucent parts to restore them.
		if (allowPickingCulledGhostParts && bestGhost.hit) {
			if (!bestVisible.hit || bestGhost.distance < bestVisible.distance) {
				return bestGhost;
			}
		}
		return bestVisible;
	}
}
