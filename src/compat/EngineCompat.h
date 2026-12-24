#pragma once

#include "foundation/Fo4TransformMath.h"
#include "foundation/ScopePoseMath.h"

#include <d3d11.h>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace FTS::Compat
{
	struct TriShapeHardwareBinding
	{
		ID3D11Buffer* vertexBuffer{ nullptr };
		ID3D11Buffer* indexBuffer{ nullptr };
		std::uint32_t vertexOffset{ 0 };
		std::uint32_t vertexStride{ 0 };
		std::uint32_t numVertices{ 0 };
		std::uint32_t indexOffset{ 0 };
		std::uint32_t indexCount{ 0 };
		bool fullPrecisionPos{ false };

		[[nodiscard]] constexpr bool Valid() const noexcept
		{
			return vertexBuffer != nullptr && indexBuffer != nullptr && indexCount > 0 && vertexStride > 0;
		}
	};

	// Safe vtable slot patcher using VirtualProtect (replaces old raw pointer hacks).
	template <class FnPtr>
	FnPtr PatchVTableSlot(std::uintptr_t vtableAddr, std::size_t slotIndex, FnPtr replacement) noexcept
	{
		auto* slotAddr = reinterpret_cast<void**>(vtableAddr) + slotIndex;
		void* newFn = nullptr;
		std::memcpy(&newFn, &replacement, sizeof(void*));

		DWORD oldProtect = 0;
		if (!::VirtualProtect(slotAddr, sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProtect)) {
			return FnPtr{};
		}
		void* prevRaw = *slotAddr;
		*slotAddr = newFn;
		::VirtualProtect(slotAddr, sizeof(void*), oldProtect, &oldProtect);

		FnPtr oldFn{};
		std::memcpy(&oldFn, &prevRaw, sizeof(void*));
		return oldFn;
	}

	// Standard AIO multi-runtime base subobject casts (no raw +0x38 arithmetic).
	[[nodiscard]] RE::BSInputEventReceiver* AsInputEventReceiver(RE::PlayerCamera* camera) noexcept;
	[[nodiscard]] RE::BSTEventSink<RE::BSAnimationGraphEvent>* AsAnimGraphSink(RE::Actor* actor) noexcept;

	// Resolve modName + localFormID across full plugins (0x00.0xFD) and light plugins (0xFE ESL).
	[[nodiscard]] RE::TESForm* LookupFormInMod(std::string_view modFileName, std::uint32_t localFormID);

	// Safe animation graph variable readers via IAnimationGraphManagerHolder.
	[[nodiscard]] bool ReadAnimGraphBool(RE::Actor* actor, const RE::BSFixedString& variableName, bool& outValue);
	[[nodiscard]] bool ReadAnimGraphInt(RE::Actor* actor, const RE::BSFixedString& variableName, std::int32_t& outValue);

	// Extract hardware D3D11 VB/IB pointers and sub-allocation byte offsets from a BSTriShape for O(1) DrawIndexed matching.
	[[nodiscard]] TriShapeHardwareBinding ExtractHardwareBinding(const RE::BSTriShape* shape) noexcept;

	struct ActorThermalIbSpan
	{
		ID3D11Buffer* indexBuffer{ nullptr };
		ID3D11Buffer* vertexBuffer{ nullptr };
		std::uint32_t indexByteOffset{ 0 };
		std::uint32_t indexByteSize{ 0 };
		std::uint32_t indexCount{ 0 };
		std::uint32_t vertexByteOffset{ 0 };
		std::uint32_t vertexByteSize{ 0 };
		std::uint32_t vertexStride{ 0 };
		std::uint32_t numVertices{ 0 };
		bool isSkinned{ false };
		bool isDynamic{ false };
	};

	struct ActorCommandBufferSpan
	{
		std::uintptr_t begin{ 0 };
		std::uintptr_t end{ 0 };
	};

	// True when a non-culled actor geometry's GPU buffers are not yet ready or still have pending async requests.
	[[nodiscard]] bool IsActorGeometryStreaming(const RE::BSGeometry* geom) noexcept;

	// Extract hardware VB/IB spans for world actors (supports BSDynamicTriShape FaceGen heads & custom dismemberment IBs).
	void ExtractActorThermalSpans(const RE::BSGeometry* geom, std::vector<ActorThermalIbSpan>& outSpans);

	// Extract per-actor BSLightingShaderProperty BSRenderPass::commandBuffer memory spans for ProcessCommandBuffer disambiguation.
	void ExtractActorCommandBufferSpans(const RE::BSGeometry* geom, std::vector<ActorCommandBufferSpan>& outSpans) noexcept;

	// Sample exterior daytime solar LWIR thermal loading and weather water-vapor atmospheric extinction [1.0.4.5].
	void SampleExteriorSunAndWeatherLwir(
		bool& outIsExterior,
		std::array<float, 4>& outSunDirWeight,
		float& outAtmExtinction) noexcept;

	// Query active world perspective depth projection (projA, projB) and TAA/Upscaler sub-pixel jitter in UV space.
	void QueryWorldDepthAndJitterUV(
		float viewportWidth,
		float viewportHeight,
		float& outJitterU,
		float& outJitterV,
		float& outProjA,
		float& outProjB) noexcept;

	// Verified Fallout 4 row-vector NiMatrix3 / NiTransform operations (never use CommonLibF4's Skyrim column-major operator*).
	[[nodiscard]] Foundation::Fo4Mat3 ToFo4Mat3(const RE::NiMatrix3& mat) noexcept;
	[[nodiscard]] RE::NiMatrix3 ToNiMatrix3(const Foundation::Fo4Mat3& mat) noexcept;
	[[nodiscard]] Foundation::Fo4Transform ToFo4Transform(const RE::NiTransform& tf) noexcept;
	[[nodiscard]] RE::NiPoint3 TransformLocalToWorld(const RE::NiTransform& worldTf, const RE::NiPoint3& localPt) noexcept;
	[[nodiscard]] RE::NiPoint3 TransformWorldToLocal(const RE::NiTransform& worldTf, const RE::NiPoint3& worldPt) noexcept;
	[[nodiscard]] RE::NiTransform ComposeNiTransformsFO4(const RE::NiTransform& parentWorld, const RE::NiTransform& childLocal) noexcept;
	[[nodiscard]] RE::NiMatrix3 ComposeNiRotateEulerFO4(const RE::NiMatrix3& baseLocalRot, float pitchDeg, float yawDeg, float rollDeg) noexcept;

	// Authoritative DrawWorld::sp1stPersonCamera pointer across OG / NG / AE (may be null prior to first DrawWorld frame).
	[[nodiscard]] const RE::NiCamera* GetFirstPersonRenderCamera() noexcept;

	// Compute accurate world-space bounding center & radius for a BSTriShape using BSGeometry::modelBound
	// (Creation Engine 1st-person weapon sub-meshes often leave worldBound.fRadius at a dummy 1.0f).
	void GetTriShapeWorldBound(const RE::BSTriShape* shape, RE::NiPoint3& outWorldCenter, float& outWorldRadius) noexcept;

	// Suppress vanilla black-screen ScopeMenu when an FTS scope configuration owns ADS.
	void CloseScopeMenuIfOpen(bool rescueStaleScopedAds = false);

	// Extract verified world-space 1st-person camera origin and orthonormal basis (Right, Forward, Up)
	// using RE::Main::WorldRootCamera() orientation (Row0=Forward, Row1=Up, Row2=Right) paired with 1st-person Camera bone origin.
	void GetFirstPersonCameraBasis(
		const RE::NiAVObject* fpCameraNode,
		Foundation::Vec3& outPos,
		Foundation::Vec3& outRight,
		Foundation::Vec3& outForward,
		Foundation::Vec3& outUp) noexcept;

	struct LiveCameraFovState
	{
		float worldFovDegrees{ 80.0f };
		float firstPersonFovDegrees{ 80.0f };
		float tanHalfWorldH{ 0.8390996f };
		float tanHalfFppH{ 0.8390996f };
		float liveAspectRatio{ 16.0f / 9.0f };
	};

	// Reads live horizontal World & First-Person projection FOVs and viewport aspect ratio across OG / NG / AE
	// directly from WorldRootCamera()->viewFrustum and DrawWorld::fAdjustedWorldFOV / fAdjustedFirstPersonFOV.
	[[nodiscard]] LiveCameraFovState QueryLiveCameraFovState(
		const RE::PlayerCamera* playerCamera,
		float fallbackAspectRatio) noexcept;
}
