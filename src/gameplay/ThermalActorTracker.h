#pragma once

#include "compat/EngineCompat.h"
#include "foundation/Fo4TransformMath.h"
#include "foundation/ThermalSignatureMath.h"

#include <d3d11.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace FTS::Gameplay
{
	enum class ActorMeshRole : std::uint8_t
	{
		kOutfitAuto = 0,
		kBareSkin = 1,
		kEyeCore = 2,
		kHairOrHeadgear = 3,
		kHeldWeapon = 4,
	};

	struct ThermalDrawRange
	{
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
		std::uint8_t stencil{ 0 };
	};

	struct ThermalVertexRange
	{
		ID3D11Buffer* buffer{ nullptr };
		std::uint32_t offset{ 0 };
		std::uint32_t size{ 1 };
		std::uint8_t stencil{ 0 };

		bool operator<(const ThermalVertexRange& other) const noexcept
		{
			if (buffer != other.buffer) return buffer < other.buffer;
			if (offset != other.offset) return offset < other.offset;
			return stencil < other.stencil;
		}
	};

	struct ThermalCommandSpan
	{
		std::uintptr_t begin{ 0 };
		std::uintptr_t end{ 0 };
		ID3D11Buffer* vb0{ nullptr };
		ID3D11Buffer* vb0Paired{ nullptr };
		std::uint32_t vb0Offset{ 0 };
		std::uint32_t vb0Size{ 0 };
		ID3D11Buffer* ib{ nullptr };
		ID3D11Buffer* ibPaired{ nullptr };
		std::uint32_t ibOffset{ 0 };
		std::uint32_t ibSize{ 0 };
		std::uint8_t stencil{ 0 };

		bool operator<(const ThermalCommandSpan& other) const noexcept
		{
			return begin != other.begin ? begin < other.begin : end < other.end;
		}
	};

	struct ThermalPtrStencil
	{
		std::uintptr_t key{ 0 };
		std::uint8_t stencil{ 0 };

		bool operator<(const ThermalPtrStencil& other) const noexcept
		{
			return key != other.key ? key < other.key : stencil < other.stencil;
		}
	};

	struct ThermalDrawSnapshot
	{
		std::vector<RE::NiPointer<RE::NiAVObject>> keepAliveRefs;
		std::vector<ThermalPtrStencil> byGeometry;
		std::vector<ThermalPtrStencil> byRenderer;
		std::vector<ThermalVertexRange> byVertexRange;
		std::vector<ThermalCommandSpan> commandSpans;
		std::unordered_map<ID3D11Buffer*, std::vector<ThermalDrawRange>> byIndexBuffer;

		bool isExterior{ false };
		std::array<float, 4> sunDirWeight{ 0.0f, 0.0f, 1.0f, 0.0f };
		float atmExtinctionScale{ 1.0f };

		std::uint32_t trackedActorCount{ 0 };
		std::uint32_t trackedMeshCount{ 0 };
		std::uint32_t trackedRangeCount{ 0 };

		[[nodiscard]] std::uint8_t LookupGeometry(const RE::BSGeometry* geom) const noexcept;
		[[nodiscard]] std::uint8_t LookupCommandStride(std::uintptr_t commandStrideAddr) const noexcept;
		[[nodiscard]] std::uint8_t LookupRenderer(const void* rendererData) const noexcept;
		[[nodiscard]] std::uint8_t LookupCommandRecords(
			char* const* records,
			ID3D11DeviceContext* context,
			UINT indexCount,
			UINT startIndexLocation) const noexcept;
		[[nodiscard]] std::uint8_t LookupVertexRange(ID3D11Buffer* d3dBuffer, std::uint32_t offset) const noexcept;
		[[nodiscard]] std::uint8_t LookupIndexed(
			ID3D11DeviceContext* context,
			UINT indexCount,
			UINT startIndexLocation,
			INT baseVertexLocation) const noexcept;
	};

	class ThermalActorTracker
	{
	public:
		static ThermalActorTracker& Get() noexcept;

		void Reset() noexcept;

		// Low-frequency (4 Hz) ledger observation while hipfiring with a thermal-capable weapon equipped.
		void ObserveEquippedOnMainThread(double nowSeconds, float coolingTauSeconds);

		// Active (8 Hz) frustum-culled actor mesh collection when thermal ADS is active.
		[[nodiscard]] std::shared_ptr<const ThermalDrawSnapshot> UpdateActiveOnMainThread(
			double nowSeconds,
			float coolingTauSeconds,
			const Foundation::Vec3& camPos,
			const Foundation::Vec3& camForward,
			float cosHalfConeAngle);

		[[nodiscard]] std::shared_ptr<const ThermalDrawSnapshot> GetLatestSnapshot() const noexcept;
		[[nodiscard]] std::uint32_t GetTrackedMeshCount() const noexcept { return m_trackedMeshes.load(std::memory_order_relaxed); }
		[[nodiscard]] std::uint32_t GetTrackedRangeCount() const noexcept { return m_trackedRanges.load(std::memory_order_relaxed); }

	private:
		ThermalActorTracker() = default;

		struct CachedGeomRole
		{
			RE::NiPointer<RE::BSGeometry> geom;
			ActorMeshRole role{ ActorMeshRole::kOutfitAuto };
		};

		struct CachedActorMeshes
		{
			std::uintptr_t rootAddr{ 0 };
			std::uintptr_t faceAddr{ 0 };
			std::uintptr_t bipedAddr{ 0 };
			std::uint64_t bipedSignature{ 0 };
			double lastWalkSeconds{ -1.0 };
			bool incompleteRead{ false };
			Foundation::Thermal::SignatureProfile profile{};
			std::vector<CachedGeomRole> geometries;
		};

		struct TrackedCoolingHandle
		{
			RE::ActorHandle handle{};
			double lastSeenSeconds{ 0.0 };
		};

		struct WalkItem
		{
			RE::NiAVObject* obj{ nullptr };
			bool inWeaponSubtree{ false };
			std::optional<ActorMeshRole> slotHint{};
		};

		static Foundation::Thermal::SignatureProfile ClassifyActor(const RE::Actor& actor, const RE::NiAVObject* root3d) noexcept;
		static std::optional<ActorMeshRole> ClassifyBipedSlotRole(
			const RE::Actor& actor,
			const RE::BIPOBJECT& bipObj,
			RE::BIPED_OBJECT slot) noexcept;
		static ActorMeshRole ClassifyActorGeometryRole(
			const RE::BSGeometry* geom,
			bool inWeaponSubtree,
			std::optional<ActorMeshRole> slotHint) noexcept;
		static std::uint8_t ResolvePartStencil(
			std::uint8_t actorBaseStencil,
			ActorMeshRole role,
			std::uint8_t weaponStencil) noexcept;

		void CollectActorMeshes(RE::Actor& actor, RE::NiAVObject* root3d, CachedActorMeshes& out);
		[[nodiscard]] ID3D11Buffer* ResolvePairedD3DBuffer(ID3D11Buffer* rawBuf) noexcept;

		Foundation::Thermal::ActorThermalLedger m_ledger;
		std::unordered_map<std::uint32_t, CachedActorMeshes> m_actorMeshCache;
		std::unordered_map<std::uint32_t, TrackedCoolingHandle> m_trackedHandles;
		std::unordered_map<ID3D11Buffer*, ID3D11Buffer*> m_pairedBufferCache;
		std::vector<WalkItem> m_walkStack;
		std::unordered_set<std::uintptr_t> m_visitedNodes;
		std::vector<Compat::ActorThermalIbSpan> m_tempSpans;
		std::vector<Compat::ActorCommandBufferSpan> m_tempCmdSpans;

		double m_lastObserveSeconds{ -1.0 };
		double m_lastActiveSampleSeconds{ -1.0 };
		double m_lastPruneSeconds{ 0.0 };

		mutable std::mutex m_snapshotMutex;
		std::shared_ptr<const ThermalDrawSnapshot> m_latestSnapshot;
		std::atomic<std::uint32_t> m_trackedMeshes{ 0 };
		std::atomic<std::uint32_t> m_trackedRanges{ 0 };
	};
}
