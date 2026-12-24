#pragma once

#include "foundation/ScopePoseMath.h"

#include <array>
#include <cmath>
#include <numbers>

namespace FTS::Foundation
{
	// Creation Engine (Fallout 4) stores NiMatrix3 as 3 row vectors (Local +X, Local +Y, Local +Z in world space),
	// matching DirectX row-vector convention (`v_row * M`), not Skyrim CommonLibSSE's column-vector `M * v_col`.
	// CommonLibF4's inherited `NiTransform::operator*` multiplies without transposing, which inverts rotation angles
	// whenever camera/weapon yaw or pitch is non-zero. All FTS 3D math uses these verified FO4 row-vector routines.
	struct Fo4Mat3
	{
		Vec3 row[3]{
			{ 1.0f, 0.0f, 0.0f },
			{ 0.0f, 1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f }
		};
	};

	struct Fo4Transform
	{
		Fo4Mat3 rotate{};
		Vec3 translate{ 0.0f, 0.0f, 0.0f };
		float scale{ 1.0f };
	};

	struct SightPlaneBasis
	{
		Vec3 right{ 1.0f, 0.0f, 0.0f };
		Vec3 forward{ 0.0f, 1.0f, 0.0f };
		Vec3 up{ 0.0f, 0.0f, 1.0f };
	};

	[[nodiscard]] constexpr Vec3 TransformVectorFO4(const Fo4Mat3& m, const Vec3& localVec) noexcept
	{
		// Row-vector multiplication: v_local.x * row[0] + v_local.y * row[1] + v_local.z * row[2]
		return {
			localVec.x * m.row[0].x + localVec.y * m.row[1].x + localVec.z * m.row[2].x,
			localVec.x * m.row[0].y + localVec.y * m.row[1].y + localVec.z * m.row[2].y,
			localVec.x * m.row[0].z + localVec.y * m.row[1].z + localVec.z * m.row[2].z
		};
	}

	[[nodiscard]] constexpr Vec3 InverseTransformVectorFO4(const Fo4Mat3& m, const Vec3& worldVec) noexcept
	{
		// Since rows of an orthonormal rotation matrix are the local axes in world space,
		// projecting worldVec onto local axes is simply { Dot(worldVec, row[0]), Dot(worldVec, row[1]), Dot(worldVec, row[2]) }.
		return {
			Dot(worldVec, m.row[0]),
			Dot(worldVec, m.row[1]),
			Dot(worldVec, m.row[2])
		};
	}

	[[nodiscard]] constexpr Fo4Mat3 MultiplyMat3FO4(const Fo4Mat3& childLocal, const Fo4Mat3& parentWorld) noexcept
	{
		// Row-vector composition: `v * (childLocal * parentWorld)` transforms each row of childLocal by parentWorld.
		return { {
			TransformVectorFO4(parentWorld, childLocal.row[0]),
			TransformVectorFO4(parentWorld, childLocal.row[1]),
			TransformVectorFO4(parentWorld, childLocal.row[2])
		} };
	}

	[[nodiscard]] constexpr Vec3 TransformLocalPointToWorldFO4(const Fo4Transform& worldTf, const Vec3& localPt) noexcept
	{
		const Vec3 rotated = TransformVectorFO4(worldTf.rotate, localPt);
		return worldTf.translate + rotated * worldTf.scale;
	}

	[[nodiscard]] inline Vec3 TransformWorldPointToLocalFO4(const Fo4Transform& worldTf, const Vec3& worldPt) noexcept
	{
		const float safeScale = (std::abs(worldTf.scale) > 1e-5f) ? worldTf.scale : 1.0f;
		const Vec3 delta = (worldPt - worldTf.translate) * (1.0f / safeScale);
		// Normalize rows defensively in case a NIF node had non-unit row lengths
		const Fo4Mat3 ortho{ {
			Normalize(worldTf.rotate.row[0]),
			Normalize(worldTf.rotate.row[1]),
			Normalize(worldTf.rotate.row[2])
		} };
		return InverseTransformVectorFO4(ortho, delta);
	}

	[[nodiscard]] constexpr Fo4Transform ComposeTransformsFO4(
		const Fo4Transform& parentWorld,
		const Fo4Transform& childLocal) noexcept
	{
		Fo4Transform out{};
		out.rotate = MultiplyMat3FO4(childLocal.rotate, parentWorld.rotate);
		out.translate = TransformLocalPointToWorldFO4(parentWorld, childLocal.translate);
		out.scale = parentWorld.scale * childLocal.scale;
		return out;
	}

	// Computes `child` expressed in `rootWorld`'s local coordinate frame (`TransformLocalPointToWorldFO4(rel, p) == TransformWorldPointToLocalFO4(rootWorld, TransformLocalPointToWorldFO4(childWorld, p))`).
	[[nodiscard]] inline Fo4Transform ComputeRelativeTransformFO4(
		const Fo4Transform& rootWorld,
		const Fo4Transform& childWorld) noexcept
	{
		const float safeRootScale = (std::abs(rootWorld.scale) > 1e-5f) ? rootWorld.scale : 1.0f;
		const Fo4Mat3 orthoRoot{ {
			Normalize(rootWorld.rotate.row[0]),
			Normalize(rootWorld.rotate.row[1]),
			Normalize(rootWorld.rotate.row[2])
		} };

		Fo4Transform rel{};
		rel.rotate = { {
			InverseTransformVectorFO4(orthoRoot, childWorld.rotate.row[0]),
			InverseTransformVectorFO4(orthoRoot, childWorld.rotate.row[1]),
			InverseTransformVectorFO4(orthoRoot, childWorld.rotate.row[2])
		} };
		rel.translate = InverseTransformVectorFO4(orthoRoot, (childWorld.translate - rootWorld.translate) * (1.0f / safeRootScale));
		rel.scale = childWorld.scale / safeRootScale;
		return rel;
	}

	[[nodiscard]] inline Fo4Mat3 MakeEulerXYZRowMatrix(float pitchDeg, float yawDeg, float rollDeg) noexcept
	{
		constexpr float kDegToRad = std::numbers::pi_v<float> / 180.0f;
		const float rx = pitchDeg * kDegToRad;
		const float ry = rollDeg * kDegToRad; // Local +Y is barrel bore axis (roll)
		const float rz = yawDeg * kDegToRad;  // Local +Z is up axis (yaw)

		const float cx = std::cos(rx), sx = std::sin(rx);
		const float cy = std::cos(ry), sy = std::sin(ry);
		const float cz = std::cos(rz), sz = std::sin(rz);

		// Row-vector active rotations in Fallout 4 right-handed local space (X=Right, Y=Forward, Z=Up):
		// Rx(pitch) around +X, Ry(roll) around +Y, Rz(yaw) around +Z, composed as Rx * Ry * Rz
		const Fo4Mat3 matX{ {
			{ 1.0f, 0.0f, 0.0f },
			{ 0.0f,   cx,   sx },
			{ 0.0f,  -sx,   cx }
		} };
		const Fo4Mat3 matY{ {
			{   cy, 0.0f,  -sy },
			{ 0.0f, 1.0f, 0.0f },
			{   sy, 0.0f,   cy }
		} };
		const Fo4Mat3 matZ{ {
			{   cz,   sz, 0.0f },
			{  -sz,   cz, 0.0f },
			{ 0.0f, 0.0f, 1.0f }
		} };
		return MultiplyMat3FO4(MultiplyMat3FO4(matX, matY), matZ);
	}

	// Resolves a stable, bind-pose-agnostic 3D sight-plane basis (Right, Forward, Up) anchored to `attachRotate`
	// (e.g. `P-Scope`, `ScopeAiming`, or `Weapon`), so procedural 3D flat lens discs sit perpendicular to the
	// weapon's physical scope tube and tilt authentically with 3D recoil/sway across all 360-degree yaw & pitch angles,
	// even on custom Blender/3dsMax weapon NIFs whose local bone axes are permuted by 90 degrees.
	[[nodiscard]] inline SightPlaneBasis ResolveWeaponSightBasisFO4(
		const Fo4Mat3& attachRotate,
		const Vec3& camRight,
		const Vec3& camForward,
		const Vec3& camUp,
		const std::array<float, 3>& localEulerDeg = { 0.0f, 0.0f, 0.0f }) noexcept
	{
		const std::array<Vec3, 3> axes{
			Normalize(attachRotate.row[0]),
			Normalize(attachRotate.row[1]),
			Normalize(attachRotate.row[2])
		};

		const Vec3 safeCamFwd = Normalize(camForward);
		const Vec3 safeCamUp = Normalize(camUp);
		const Vec3 safeCamRight = Normalize(camRight);

		// 1. Pick the signed bone axis aligned with the weapon barrel / camera sightline
		int fwdIdx = 1;
		float bestFwdAbs = -1.0f;
		float bestFwdSigned = 1.0f;
		for (int i = 0; i < 3; ++i) {
			const float d = Dot(axes[static_cast<std::size_t>(i)], safeCamFwd);
			if (std::abs(d) > bestFwdAbs) {
				bestFwdAbs = std::abs(d);
				bestFwdSigned = d;
				fwdIdx = i;
			}
		}

		SightPlaneBasis basis{};
		if (bestFwdAbs < 0.25f) {
			basis = { safeCamRight, safeCamFwd, safeCamUp };
		} else {
			const Vec3 weapFwd = axes[static_cast<std::size_t>(fwdIdx)] * (bestFwdSigned >= 0.0f ? 1.0f : -1.0f);

			// 2. Among the remaining two orthogonal bone axes, pick the signed axis aligned with camera Up
			int upIdx = 2;
			float bestUpAbs = -1.0f;
			float bestUpSigned = 1.0f;
			for (int i = 0; i < 3; ++i) {
				if (i == fwdIdx) {
					continue;
				}
				const float d = Dot(axes[static_cast<std::size_t>(i)], safeCamUp);
				if (std::abs(d) > bestUpAbs) {
					bestUpAbs = std::abs(d);
					bestUpSigned = d;
					upIdx = i;
				}
			}

			Vec3 rawUp = axes[static_cast<std::size_t>(upIdx)] * (bestUpSigned >= 0.0f ? 1.0f : -1.0f);
			// Fallout 4 world space is right-handed (+X=East/Right, +Y=North/Forward, +Z=Up): Forward x Up = +Right
			const Vec3 weapRight = Normalize(Cross(weapFwd, rawUp));
			const Vec3 weapUp = Normalize(Cross(weapRight, weapFwd));
			basis = { weapRight, weapFwd, weapUp };
		}

		// 3. Apply optional user local Euler fine-tuning [Pitch, Yaw, Roll] in the resolved sight basis
		if (std::abs(localEulerDeg[0]) > 1e-4f ||
			std::abs(localEulerDeg[1]) > 1e-4f ||
			std::abs(localEulerDeg[2]) > 1e-4f) {
			const Fo4Mat3 baseMat{ { basis.right, basis.forward, basis.up } };
			const Fo4Mat3 deltaMat = MakeEulerXYZRowMatrix(localEulerDeg[0], localEulerDeg[1], localEulerDeg[2]);
			const Fo4Mat3 finalMat = MultiplyMat3FO4(deltaMat, baseMat);
			basis.right = Normalize(finalMat.row[0]);
			basis.forward = Normalize(finalMat.row[1]);
			basis.up = Normalize(finalMat.row[2]);
		}
		return basis;
	}

	// Builds Fallout 4's exact row-major 4x4 View Matrix mapping (+camRight -> +ViewX, +camUp -> +ViewY, +camForward -> +ViewZ).
	// NOTE: Never use DirectX::XMMatrixLookToLH directly on FO4 world vectors because FO4 world space is right-handed
	// (Forward x Up = +Right), whereas XMMatrixLookToLH computes (Up x Forward = -Right), mirroring X horizontally.
	[[nodiscard]] constexpr std::array<float, 16> BuildFo4RowMajorViewMatrix(
		const Vec3& camPos,
		const Vec3& camRight,
		const Vec3& camForward,
		const Vec3& camUp) noexcept
	{
		const float tx = -Dot(camPos, camRight);
		const float ty = -Dot(camPos, camUp);
		const float tz = -Dot(camPos, camForward);
		return {
			camRight.x, camUp.x, camForward.x, 0.0f,
			camRight.y, camUp.y, camForward.y, 0.0f,
			camRight.z, camUp.z, camForward.z, 0.0f,
			tx,         ty,      tz,           1.0f
		};
	}
}
