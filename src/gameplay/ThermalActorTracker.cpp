#include "gameplay/ThermalActorTracker.h"

#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace FTS::Gameplay
{
	namespace
	{
		using namespace Foundation::Thermal;

		bool IsWeaponAttachmentNodeName(std::string_view name) noexcept
		{
			if (name.size() < 6) {
				return false;
			}
			constexpr std::string_view kPrefix = "weapon";
			for (std::size_t i = 0; i < kPrefix.size(); ++i) {
				const char c = (name[i] >= 'A' && name[i] <= 'Z') ? static_cast<char>(name[i] - 'A' + 'a') : name[i];
				if (c != kPrefix[i]) {
					return false;
				}
			}
			return true;
		}

		bool IsExplicitSkinDiffusePath(std::string_view texPath) noexcept
		{
			if (texPath.empty()) {
				return false;
			}
			if (ContainsIgnoreCase(texPath, "armor") ||
				ContainsIgnoreCase(texPath, "outfit") ||
				ContainsIgnoreCase(texPath, "cloth") ||
				ContainsIgnoreCase(texPath, "underarmor") ||
				ContainsIgnoreCase(texPath, "vaultsuit") ||
				ContainsIgnoreCase(texPath, "hair") ||
				ContainsIgnoreCase(texPath, "beard") ||
				ContainsIgnoreCase(texPath, "helmet") ||
				ContainsIgnoreCase(texPath, "weapon")) {
				return false;
			}
			return ContainsIgnoreCase(texPath, "basehuman") ||
			       ContainsIgnoreCase(texPath, "femalebody") ||
			       ContainsIgnoreCase(texPath, "malebody") ||
			       ContainsIgnoreCase(texPath, "femalehand") ||
			       ContainsIgnoreCase(texPath, "malehand") ||
			       ContainsIgnoreCase(texPath, "femalehead") ||
			       ContainsIgnoreCase(texPath, "malehead") ||
			       ContainsIgnoreCase(texPath, "ghoulbody") ||
			       ContainsIgnoreCase(texPath, "ghoulhand") ||
			       ContainsIgnoreCase(texPath, "supermutantbody");
		}

		bool IsExplicitHeadgearOrMaskPath(std::string_view texPath) noexcept
		{
			if (texPath.empty()) {
				return false;
			}
			return ContainsIgnoreCase(texPath, "gasmask") ||
			       ContainsIgnoreCase(texPath, "helmet") ||
			       ContainsIgnoreCase(texPath, "headgear") ||
			       ContainsIgnoreCase(texPath, "goggles") ||
			       ContainsIgnoreCase(texPath, "glasses") ||
			       ContainsIgnoreCase(texPath, "bandana") ||
			       ContainsIgnoreCase(texPath, "eyewear") ||
			       ContainsIgnoreCase(texPath, "visor") ||
			       ContainsIgnoreCase(texPath, "welding");
		}

		bool IsActorWithinThermalCone(
			const RE::Actor& actor,
			const RE::NiAVObject* root3d,
			const Foundation::Vec3& camPos,
			const Foundation::Vec3& camForward,
			float cosHalfConeAngle) noexcept
		{
			Foundation::Vec3 center{};
			float radius = 95.0f;
			if (root3d && std::isfinite(root3d->worldBound.center.x + root3d->worldBound.center.y + root3d->worldBound.center.z + root3d->worldBound.fRadius)) {
				center = { root3d->worldBound.center.x, root3d->worldBound.center.y, root3d->worldBound.center.z };
				radius = std::clamp(root3d->worldBound.fRadius, 60.0f, 320.0f);
			} else {
				const auto pos = actor.GetPosition();
				center = { pos.x, pos.y, pos.z + 64.0f };
			}

			const Foundation::Vec3 toActor = center - camPos;
			const float distSq = Foundation::Dot(toActor, toActor);
			// Always retain nearby actors (within ~320 units) regardless of facing angle
			const float nearKeep = 320.0f + radius;
			if (distSq <= nearKeep * nearKeep) {
				return true;
			}
			const float dist = std::sqrt(distSq);
			const float proj = Foundation::Dot(toActor, camForward);
			// Expand cone by actor bounding radius so partially visible actors never pop out
			return (proj + radius) >= (dist * cosHalfConeAngle);
		}
	}

	std::uint8_t ThermalDrawSnapshot::LookupGeometry(const RE::BSGeometry* geom) const noexcept
	{
		if (!geom || byGeometry.empty()) {
			return 0;
		}
		const auto addr = reinterpret_cast<std::uintptr_t>(geom);
		const auto it = std::lower_bound(
			byGeometry.begin(),
			byGeometry.end(),
			addr,
			[](const ThermalPtrStencil& a, std::uintptr_t k) noexcept { return a.key < k; });
		if (it != byGeometry.end() && it->key == addr) {
			return it->stencil == kStencilAmbiguousShared ? 0u : it->stencil;
		}
		return 0;
	}

	std::uint8_t ThermalDrawSnapshot::LookupCommandStride(std::uintptr_t commandStrideAddr) const noexcept
	{
		if (!commandStrideAddr || commandSpans.empty()) {
			return 0;
		}
		auto it = std::upper_bound(
			commandSpans.begin(),
			commandSpans.end(),
			commandStrideAddr,
			[](std::uintptr_t addr, const ThermalCommandSpan& s) noexcept { return addr < s.begin; });
		if (it != commandSpans.begin()) {
			--it;
			if (commandStrideAddr >= it->begin && commandStrideAddr < it->end) {
				return it->stencil == kStencilAmbiguousShared ? 0u : it->stencil;
			}
		}
		return 0;
	}

	std::uint8_t ThermalDrawSnapshot::LookupRenderer(const void* rendererData) const noexcept
	{
		if (!rendererData || byRenderer.empty()) {
			return 0;
		}
		const auto addr = reinterpret_cast<std::uintptr_t>(rendererData);
		const auto it = std::lower_bound(
			byRenderer.begin(),
			byRenderer.end(),
			addr,
			[](const ThermalPtrStencil& a, std::uintptr_t k) noexcept { return a.key < k; });
		if (it != byRenderer.end() && it->key == addr) {
			return it->stencil == kStencilAmbiguousShared ? 0u : it->stencil;
		}
		return 0;
	}

	std::uint8_t ThermalDrawSnapshot::LookupCommandRecords(
		char* const* records,
		ID3D11DeviceContext* context,
		UINT indexCount,
		UINT startIndexLocation) const noexcept
	{
		if (!records || !context || commandSpans.empty() || indexCount == 0u) {
			return 0;
		}

		Microsoft::WRL::ComPtr<ID3D11Buffer> ib;
		DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN;
		UINT ibOffset = 0;
		context->IAGetIndexBuffer(ib.ReleaseAndGetAddressOf(), &ibFmt, &ibOffset);
		const std::uint64_t idxByteSize = (ibFmt == DXGI_FORMAT_R32_UINT) ? 4ull : 2ull;
		const std::uint64_t drawStart = static_cast<std::uint64_t>(ibOffset) + static_cast<std::uint64_t>(startIndexLocation) * idxByteSize;
		const std::uint64_t drawEnd = drawStart + static_cast<std::uint64_t>(indexCount) * idxByteSize;

		Microsoft::WRL::ComPtr<ID3D11Buffer> vb0;
		UINT vb0Stride = 0;
		UINT vb0Offset = 0;
		context->IAGetVertexBuffers(0, 1, vb0.ReleaseAndGetAddressOf(), &vb0Stride, &vb0Offset);

		std::uint8_t matchedWarm = 0;
		bool hasCold = false;
		bool hasConflict = false;

		for (std::size_t i = 0; i < 256u && records[i] != nullptr; ++i) {
			const auto recAddr = reinterpret_cast<std::uintptr_t>(records[i]);
			auto it = std::lower_bound(
				commandSpans.begin(),
				commandSpans.end(),
				recAddr,
				[](const ThermalCommandSpan& s, std::uintptr_t k) noexcept { return s.begin < k; });
			for (; it != commandSpans.end() && it->begin == recAddr; ++it) {
				bool ibMatch = false;
				if (ib && it->ibSize >= 6u && (ib.Get() == it->ib || (it->ibPaired && ib.Get() == it->ibPaired))) {
					const std::uint64_t spanStart = it->ibOffset;
					const std::uint64_t spanEnd = spanStart + it->ibSize;
					ibMatch = (drawStart >= spanStart && drawEnd <= spanEnd);
				}
				bool vbMatch = false;
				if (!ibMatch && vb0 && it->vb0Size > 0u &&
					(vb0.Get() == it->vb0 || (it->vb0Paired && vb0.Get() == it->vb0Paired))) {
					const std::uint64_t vEnd = static_cast<std::uint64_t>(it->vb0Offset) + it->vb0Size;
					vbMatch = (vb0Offset >= it->vb0Offset && static_cast<std::uint64_t>(vb0Offset) < vEnd);
				}
				if (!ibMatch && !vbMatch) {
					continue;
				}
				const bool isWarm = (it->stencil >= kStencilActorWeaponMin) && (it->stencil != kStencilAmbiguousShared);
				if (isWarm) {
					if (matchedWarm != 0u && ConflictingSharedStencils(matchedWarm, it->stencil)) {
						hasConflict = true;
					} else {
						matchedWarm = std::max(matchedWarm, it->stencil);
					}
				} else {
					hasCold = true;
				}
			}
		}
		if (hasCold || hasConflict) {
			return 0;
		}
		return matchedWarm;
	}

	std::uint8_t ThermalDrawSnapshot::LookupVertexRange(ID3D11Buffer* d3dBuffer, std::uint32_t offset) const noexcept
	{
		if (!d3dBuffer || byVertexRange.empty()) {
			return 0;
		}
		const ThermalVertexRange probe{ d3dBuffer, offset, 0u, 0xFFu };
		auto it = std::upper_bound(
			byVertexRange.begin(),
			byVertexRange.end(),
			probe,
			[](const ThermalVertexRange& a, const ThermalVertexRange& b) noexcept {
				return a.buffer != b.buffer ? a.buffer < b.buffer : a.offset < b.offset;
			});
		if (it != byVertexRange.begin()) {
			--it;
			const std::uint64_t endOff = static_cast<std::uint64_t>(it->offset) + std::max(it->size, 1u);
			if (it->buffer == d3dBuffer && offset >= it->offset && static_cast<std::uint64_t>(offset) < endOff) {
				return it->stencil == kStencilAmbiguousShared ? 0u : it->stencil;
			}
		}
		return 0;
	}

	std::uint8_t ThermalDrawSnapshot::LookupIndexed(
		ID3D11DeviceContext* context,
		UINT indexCount,
		UINT startIndexLocation,
		INT baseVertexLocation) const noexcept
	{
		if (!context || indexCount == 0u || (indexCount % 3u) != 0u || byIndexBuffer.empty()) {
			return 0;
		}

		Microsoft::WRL::ComPtr<ID3D11Buffer> ib;
		DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN;
		UINT ibOffset = 0;
		context->IAGetIndexBuffer(ib.ReleaseAndGetAddressOf(), &ibFmt, &ibOffset);
		if (!ib || (ibFmt != DXGI_FORMAT_R16_UINT && ibFmt != DXGI_FORMAT_R32_UINT)) {
			return 0;
		}

		const auto groupIt = byIndexBuffer.find(ib.Get());
		if (groupIt == byIndexBuffer.end() || groupIt->second.empty()) {
			return 0;
		}

		const std::uint64_t idxByteSize = (ibFmt == DXGI_FORMAT_R32_UINT) ? 4ull : 2ull;
		const std::uint64_t drawStart = static_cast<std::uint64_t>(ibOffset) + static_cast<std::uint64_t>(startIndexLocation) * idxByteSize;
		const std::uint64_t drawEnd = drawStart + static_cast<std::uint64_t>(indexCount) * idxByteSize;

		Microsoft::WRL::ComPtr<ID3D11Buffer> vb;
		UINT stride = 0;
		UINT vbOffset = 0;
		context->IAGetVertexBuffers(0, 1, vb.ReleaseAndGetAddressOf(), &stride, &vbOffset);
		const bool hasVb0 = (vb != nullptr && stride > 0u);
		const std::int64_t vertexStart = hasVb0
			? (static_cast<std::int64_t>(vbOffset) + static_cast<std::int64_t>(baseVertexLocation) * static_cast<std::int64_t>(stride))
			: 0;

		std::uint8_t exactStencil = 0;
		std::uint8_t posedStencil = 0;
		bool exactConflict = false;
		bool posedConflict = false;
		bool exactHasCold = false;
		bool overlapHasCold = false;

		const std::uint64_t triByteStride = 3ull * idxByteSize;
		for (const auto& mesh : groupIt->second) {
			const std::uint64_t meshStart = mesh.indexByteOffset;
			const std::uint64_t meshByteSize = (mesh.indexByteSize > 0u)
				? static_cast<std::uint64_t>(mesh.indexByteSize)
				: (static_cast<std::uint64_t>(mesh.indexCount) * 2ull);
			const std::uint64_t meshEnd = meshStart + meshByteSize;
			if (drawStart >= meshEnd || drawEnd <= meshStart) {
				continue;
			}
			const bool isWarm = (mesh.stencil >= kStencilActorWeaponMin) && (mesh.stencil != kStencilAmbiguousShared);
			if (!isWarm) {
				overlapHasCold = true;
			}
			if (drawStart < meshStart || drawEnd > meshEnd || ((drawStart - meshStart) % triByteStride) != 0ull) {
				continue;
			}

			const std::uint64_t vbSpan = (mesh.vertexByteSize > 0u)
				? static_cast<std::uint64_t>(mesh.vertexByteSize)
				: (static_cast<std::uint64_t>(mesh.numVertices) * mesh.vertexStride);
			const bool sameVertex =
				hasVb0 &&
				(mesh.vertexBuffer != nullptr) &&
				(vb.Get() == mesh.vertexBuffer) &&
				(mesh.isDynamic || (mesh.vertexStride > 0u && stride == mesh.vertexStride)) &&
				(vertexStart >= static_cast<std::int64_t>(mesh.vertexByteOffset)) &&
				(vbSpan > 0u && static_cast<std::uint64_t>(vertexStart) < static_cast<std::uint64_t>(mesh.vertexByteOffset) + vbSpan);

			if (sameVertex) {
				if (isWarm) {
					if (exactStencil != 0u && ConflictingSharedStencils(exactStencil, mesh.stencil)) {
						exactConflict = true;
					} else {
						exactStencil = std::max(exactStencil, mesh.stencil);
					}
				} else {
					exactHasCold = true;
				}
			}

			if ((mesh.isSkinned || mesh.isDynamic) && isWarm) {
				if (posedStencil != 0u && ConflictingSharedStencils(posedStencil, mesh.stencil)) {
					posedConflict = true;
				} else {
					posedStencil = std::max(posedStencil, mesh.stencil);
				}
			}
		}

		if (exactStencil != 0u) {
			return (exactHasCold || exactConflict) ? 0u : exactStencil;
		}
		return (overlapHasCold || posedConflict) ? 0u : posedStencil;
	}

	ThermalActorTracker& ThermalActorTracker::Get() noexcept
	{
		static ThermalActorTracker instance;
		return instance;
	}

	void ThermalActorTracker::Reset() noexcept
	{
		m_ledger.Clear();
		m_actorMeshCache.clear();
		m_trackedHandles.clear();
		m_pairedBufferCache.clear();
		m_lastObserveSeconds = -1.0;
		m_lastActiveSampleSeconds = -1.0;
		m_lastPruneSeconds = 0.0;
		m_trackedMeshes.store(0, std::memory_order_relaxed);
		m_trackedRanges.store(0, std::memory_order_relaxed);
		std::lock_guard lock(m_snapshotMutex);
		m_latestSnapshot.reset();
	}

	ID3D11Buffer* ThermalActorTracker::ResolvePairedD3DBuffer(ID3D11Buffer* rawBuf) noexcept
	{
		if (!rawBuf) {
			return nullptr;
		}
		if (const auto it = m_pairedBufferCache.find(rawBuf); it != m_pairedBufferCache.end()) {
			return it->second;
		}
		if (m_pairedBufferCache.size() > 4096u) {
			m_pairedBufferCache.clear();
		}
		ID3D11Buffer* pairedPtr = nullptr;
		Microsoft::WRL::ComPtr<ID3D11DeviceChild> child;
		Microsoft::WRL::ComPtr<ID3D11Buffer> paired;
		if (SUCCEEDED(rawBuf->QueryInterface(IID_PPV_ARGS(child.ReleaseAndGetAddressOf()))) &&
			SUCCEEDED(child.As(&paired)) &&
			paired &&
			paired.Get() != rawBuf) {
			pairedPtr = paired.Get();
		}
		m_pairedBufferCache.emplace(rawBuf, pairedPtr);
		return pairedPtr;
	}

	std::shared_ptr<const ThermalDrawSnapshot> ThermalActorTracker::GetLatestSnapshot() const noexcept
	{
		std::lock_guard lock(m_snapshotMutex);
		return m_latestSnapshot;
	}

	SignatureProfile ThermalActorTracker::ClassifyActor(const RE::Actor& actor, const RE::NiAVObject* root3d) noexcept
	{
		std::string_view raceId{};
		if (actor.race && actor.race->formEditorID.c_str()) {
			raceId = actor.race->formEditorID.c_str();
		}
		bool mechanicalKeyword = false;
		bool powerArmorKeyword = false;
		if (actor.race) {
			actor.race->ForEachKeyword([&](RE::BGSKeyword* kw) {
				if (kw && kw->formEditorID.c_str()) {
					const std::string_view id{ kw->formEditorID.c_str() };
					if (ContainsIgnoreCase(id, "ActorTypeRobot") ||
						ContainsIgnoreCase(id, "ActorTypeTurret") ||
						ContainsIgnoreCase(id, "Robot") ||
						ContainsIgnoreCase(id, "Turret")) {
						mechanicalKeyword = true;
					}
					if (ContainsIgnoreCase(id, "PowerArmor")) {
						powerArmorKeyword = true;
					}
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		if (!powerArmorKeyword && root3d && root3d->name.c_str()) {
			if (ContainsIgnoreCase(root3d->name.c_str(), "PowerArmor")) {
				powerArmorKeyword = true;
			}
		}
		return ClassifyRaceEditorId(raceId, powerArmorKeyword, mechanicalKeyword);
	}

	std::optional<ActorMeshRole> ThermalActorTracker::ClassifyBipedSlotRole(
		const RE::Actor& actor,
		const RE::BIPOBJECT& bipObj,
		RE::BIPED_OBJECT slot) noexcept
	{
		using S = RE::BIPED_OBJECT;
		const auto idx = std::to_underlying(slot);
		if (idx >= std::to_underlying(S::kWeaponHand)) {
			return ActorMeshRole::kHeldWeapon;
		}
		switch (slot) {
		case S::kEyes:
			return ActorMeshRole::kEyeCore;
		case S::kFaceGenHead:
		case S::kMouth:
		case S::kNeck:
		case S::kScalp:
			return ActorMeshRole::kBareSkin;
		case S::kHairTop:
		case S::kHairLong:
		case S::kBeard:
		case S::kAboveTorso:
		case S::kAboveLeftArm:
		case S::kAboveRightArm:
		case S::kAboveLeftLeg:
		case S::kAboveRightLeg:
		case S::kHeadband:
		case S::kShield:
		case S::kPipboy:
			return ActorMeshRole::kHairOrHeadgear;
		case S::kBody:
		case S::kLeftHand:
		case S::kRightHand: {
			const RE::TESForm* raceSkin = actor.race ? reinterpret_cast<const RE::TESForm*>(actor.race->formSkin) : nullptr;
			if (!bipObj.parent.object || (raceSkin && bipObj.parent.object == raceSkin)) {
				return ActorMeshRole::kBareSkin;
			}
			return ActorMeshRole::kOutfitAuto;
		}
		case S::kUnderTorso:
		case S::kUnderLeftArm:
		case S::kUnderRightArm:
		case S::kUnderLeftLeg:
		case S::kUnderRightLeg:
			return ActorMeshRole::kOutfitAuto;
		default:
			return std::nullopt;
		}
	}

	ActorMeshRole ThermalActorTracker::ClassifyActorGeometryRole(
		const RE::BSGeometry* geom,
		bool inWeaponSubtree,
		std::optional<ActorMeshRole> slotHint) noexcept
	{
		if (inWeaponSubtree || slotHint == ActorMeshRole::kHeldWeapon) {
			return ActorMeshRole::kHeldWeapon;
		}
		if (!geom) {
			return slotHint.value_or(ActorMeshRole::kOutfitAuto);
		}

		const RE::BSShaderProperty* shaderProp = nullptr;
		if (const RE::NiProperty* rawProp = geom->properties[1].get()) {
			static const auto lightingVt = RE::BSLightingShaderProperty::VTABLE[0].address();
			const auto vt = *reinterpret_cast<const std::uintptr_t*>(rawProp);
			if (vt == lightingVt) {
				shaderProp = static_cast<const RE::BSShaderProperty*>(rawProp);
			}
		}

		if (shaderProp) {
			using F = RE::BSShaderProperty::EShaderPropertyFlag;
			if (shaderProp->flags.any(F::kEyeReflect)) {
				return ActorMeshRole::kEyeCore;
			}
			if (shaderProp->flags.any(F::kHairTint)) {
				return ActorMeshRole::kHairOrHeadgear;
			}
			if (shaderProp->flags.any(F::kFace, F::kFaceGenRGBTint)) {
				return ActorMeshRole::kBareSkin;
			}
			if (auto* mat = shaderProp->material) {
				switch (mat->GetFeature()) {
				case RE::BSShaderMaterial::Feature::kEye:
					return ActorMeshRole::kEyeCore;
				case RE::BSShaderMaterial::Feature::kHairTint:
					return ActorMeshRole::kHairOrHeadgear;
				case RE::BSShaderMaterial::Feature::kFace:
				case RE::BSShaderMaterial::Feature::kSkinTint:
					return ActorMeshRole::kBareSkin;
				default:
					break;
				}
				if (mat->GetType() == RE::BSShaderMaterial::Type::kLighting) {
					const auto* lightMat = static_cast<const RE::BSLightingShaderMaterialBase*>(mat);
					if (lightMat->diffuseTexture && lightMat->diffuseTexture->name.c_str()) {
						const std::string_view diffPath{ lightMat->diffuseTexture->name.c_str() };
						if (IsExplicitSkinDiffusePath(diffPath)) {
							return ActorMeshRole::kBareSkin;
						}
						if (IsExplicitHeadgearOrMaskPath(diffPath)) {
							return ActorMeshRole::kHairOrHeadgear;
						}
					}
				}
			}
		}

		if (const_cast<RE::BSGeometry*>(geom)->IsDynamicTriShape() != nullptr) {
			return ActorMeshRole::kBareSkin;
		}
		if (slotHint.has_value()) {
			return *slotHint;
		}
		if (!geom->skinInstance && !geom->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED)) {
			return ActorMeshRole::kHairOrHeadgear;
		}
		return ActorMeshRole::kOutfitAuto;
	}

	std::uint8_t ThermalActorTracker::ResolvePartStencil(
		std::uint8_t actorBaseStencil,
		ActorMeshRole role,
		std::uint8_t weaponStencil) noexcept
	{
		if (actorBaseStencil <= kStencilColdCorpse) {
			return (role == ActorMeshRole::kHeldWeapon && weaponStencil > kStencilActorWeaponMin)
				? weaponStencil
				: actorBaseStencil;
		}
		if (role == ActorMeshRole::kHeldWeapon) {
			return std::clamp(weaponStencil, kStencilActorWeaponMin, kStencilActorWeaponMax);
		}
		if (actorBaseStencil >= kStencilBiologicalMin) {
			BioPartTier tier = BioPartTier::kOutfitAuto;
			switch (role) {
			case ActorMeshRole::kBareSkin:
				tier = BioPartTier::kBareSkin;
				break;
			case ActorMeshRole::kEyeCore:
				tier = BioPartTier::kEyeCore;
				break;
			case ActorMeshRole::kHairOrHeadgear:
				tier = BioPartTier::kHairOrHeadgear;
				break;
			default:
				tier = BioPartTier::kOutfitAuto;
				break;
			}
			return ApplyBiologicalPartTier(actorBaseStencil, tier);
		}
		return actorBaseStencil;
	}

	void ThermalActorTracker::CollectActorMeshes(RE::Actor& actor, RE::NiAVObject* root3d, CachedActorMeshes& out)
	{
		m_walkStack.clear();
		m_visitedNodes.clear();

		auto pushRoot = [&](RE::NiAVObject* node, bool weapon = false, std::optional<ActorMeshRole> hint = std::nullopt) {
			if (node) {
				m_walkStack.push_back({ node, weapon, hint });
			}
		};

		// Push general root3d first so LIFO stack visits specific Biped & FaceGen subtrees FIRST with primary slot hints.
		pushRoot(root3d);
		if (const auto& bipedPtr = actor.GetCurrentBiped(); bipedPtr) {
			if (bipedPtr->root && bipedPtr->root != root3d) {
				pushRoot(bipedPtr->root);
			}
			for (std::int32_t i = 0; i < std::to_underlying(RE::BIPED_OBJECT::kTotal); ++i) {
				const auto slot = static_cast<RE::BIPED_OBJECT>(i);
				const auto& bipObj = bipedPtr->object[i];
				const auto roleHint = ClassifyBipedSlotRole(actor, bipObj, slot);
				auto* clone = bipObj.partClone.get();
				if (clone) {
					pushRoot(clone, roleHint == ActorMeshRole::kHeldWeapon, roleHint);
				}
				auto* bufferedClone = bipedPtr->bufferedObjects[i].partClone.get();
				if (bufferedClone && bufferedClone != clone) {
					const auto bufHint = ClassifyBipedSlotRole(actor, bipedPtr->bufferedObjects[i], slot);
					pushRoot(bufferedClone, bufHint == ActorMeshRole::kHeldWeapon, bufHint);
				}
			}
		}
		pushRoot(actor.GetFaceNode(), false, ActorMeshRole::kBareSkin);
		pushRoot(actor.GetFaceNodeSkinned(), false, ActorMeshRole::kBareSkin);

		std::size_t guard = 0;
		while (!m_walkStack.empty() && ++guard <= 4096u) {
			const WalkItem cur = m_walkStack.back();
			m_walkStack.pop_back();
			RE::NiAVObject* obj = cur.obj;
			if (!obj || obj->GetAppCulled()) {
				continue;
			}
			const auto objAddr = reinterpret_cast<std::uintptr_t>(obj);
			if (!m_visitedNodes.insert(objAddr).second) {
				continue;
			}

			bool weaponBranch = cur.inWeaponSubtree;
			if (!weaponBranch && obj->name.c_str()) {
				weaponBranch = IsWeaponAttachmentNodeName(obj->name.c_str());
			}
			const std::optional<ActorMeshRole> slotHint =
				weaponBranch ? std::optional<ActorMeshRole>(ActorMeshRole::kHeldWeapon) : cur.slotHint;

			if (auto* node = obj->IsNode()) {
				for (const auto& child : node->children) {
					if (child) {
						m_walkStack.push_back({ child.get(), weaponBranch, slotHint });
					}
				}
			} else if (auto* geom = obj->IsGeometry()) {
				const ActorMeshRole role = ClassifyActorGeometryRole(geom, weaponBranch, slotHint);
				out.geometries.push_back({ RE::NiPointer<RE::BSGeometry>{ geom }, role });
			}
		}
	}

	void ThermalActorTracker::ObserveEquippedOnMainThread(double nowSeconds, float coolingTauSeconds)
	{
		if (m_lastObserveSeconds >= 0.0 && (nowSeconds - m_lastObserveSeconds) < 0.25) {
			return;
		}
		m_lastObserveSeconds = nowSeconds;

		auto* lists = RE::ProcessLists::GetSingleton();
		if (!lists) {
			return;
		}
		auto* player = RE::PlayerCharacter::GetSingleton();

		auto observeList = [&](const RE::BSTArray<RE::ActorHandle>& handles) {
			for (const auto& handle : handles) {
				const auto actorPtr = handle.get();
				RE::Actor* actor = actorPtr.get();
				if (!actor || actor == player || actor->IsPlayerRef() || actor->IsDisabled()) {
					continue;
				}
				const std::uint32_t formId = actor->GetFormID();
				const bool dead = actor->IsDead(false);
				const bool firing = !dead && (actor->gunState == RE::GUN_STATE::kFire ||
				                              actor->gunState == RE::GUN_STATE::kFireSighted ||
				                              actor->recoil != 0);
				const std::uint8_t st = m_ledger.Evaluate(
					formId,
					ClassifyActor(*actor, actor->Get3D()),
					dead,
					nowSeconds,
					coolingTauSeconds);
				(void)m_ledger.EvaluateWeapon(formId, firing, nowSeconds);
				if (!dead || st >= kStencilMechanicalMin) {
					m_trackedHandles[formId] = { handle, nowSeconds };
				}
			}
		};

		observeList(lists->highActorHandles);
		observeList(lists->middleHighActorHandles);
		observeList(lists->middleLowActorHandles);
		observeList(lists->lowActorHandles);

		if (nowSeconds - m_lastPruneSeconds > 30.0) {
			m_ledger.PruneStale(nowSeconds);
			std::erase_if(m_trackedHandles, [&](const auto& kv) {
				return (nowSeconds - kv.second.lastSeenSeconds) > 180.0;
			});
			m_lastPruneSeconds = nowSeconds;
		}
	}

	std::shared_ptr<const ThermalDrawSnapshot> ThermalActorTracker::UpdateActiveOnMainThread(
		double nowSeconds,
		float coolingTauSeconds,
		const Foundation::Vec3& camPos,
		const Foundation::Vec3& camForward,
		float cosHalfConeAngle)
	{
		if (m_lastActiveSampleSeconds >= 0.0 && (nowSeconds - m_lastActiveSampleSeconds) < 0.125) {
			std::lock_guard lock(m_snapshotMutex);
			if (m_latestSnapshot) {
				return m_latestSnapshot;
			}
		}
		m_lastActiveSampleSeconds = nowSeconds;
		m_lastObserveSeconds = nowSeconds;

		if (nowSeconds - m_lastPruneSeconds > 30.0) {
			m_ledger.PruneStale(nowSeconds);
			if (m_actorMeshCache.size() > 256u) {
				std::erase_if(m_actorMeshCache, [&](const auto& kv) noexcept {
					return (nowSeconds - kv.second.lastWalkSeconds) > 60.0;
				});
			}
			std::erase_if(m_trackedHandles, [&](const auto& kv) noexcept {
				return (nowSeconds - kv.second.lastSeenSeconds) > 180.0;
			});
			m_lastPruneSeconds = nowSeconds;
		}

		auto snap = std::make_shared<ThermalDrawSnapshot>();
		Compat::SampleExteriorSunAndWeatherLwir(snap->isExterior, snap->sunDirWeight, snap->atmExtinctionScale);

		auto* lists = RE::ProcessLists::GetSingleton();
		if (!lists) {
			std::lock_guard lock(m_snapshotMutex);
			m_latestSnapshot = snap;
			return snap;
		}
		auto* player = RE::PlayerCharacter::GetSingleton();

		snap->keepAliveRefs.reserve(256);
		snap->byGeometry.reserve(256);
		snap->byRenderer.reserve(256);
		snap->byVertexRange.reserve(256);
		snap->commandSpans.reserve(512);
		std::vector<std::uint32_t> visitedFormIds;
		visitedFormIds.reserve(96);

		auto visitActor = [&](RE::Actor* actor, RE::ActorHandle handle) {
			if (!actor || actor == player || actor->IsPlayerRef() || actor->IsDisabled()) {
				return;
			}
			const std::uint32_t formId = actor->GetFormID();
			if (formId == 0u || std::find(visitedFormIds.begin(), visitedFormIds.end(), formId) != visitedFormIds.end()) {
				return;
			}
			visitedFormIds.push_back(formId);

			auto* root3d = actor->Get3D(false);
			const bool isDead = actor->IsDead(false);
			const bool isFiring = !isDead && (actor->gunState == RE::GUN_STATE::kFire ||
			                                  actor->gunState == RE::GUN_STATE::kFireSighted ||
			                                  actor->recoil != 0);

			auto& cached = m_actorMeshCache[formId];
			if (cached.lastWalkSeconds < 0.0) {
				cached.profile = ClassifyActor(*actor, root3d);
			}

			const std::uint8_t baseStencil = m_ledger.Evaluate(
				formId,
				cached.profile,
				isDead,
				nowSeconds,
				coolingTauSeconds);
			const std::uint8_t weaponStencil = m_ledger.EvaluateWeapon(formId, isFiring, nowSeconds);

			if (!isDead || baseStencil >= kStencilMechanicalMin || weaponStencil > kStencilActorWeaponMin) {
				if (handle) {
					m_trackedHandles[formId] = { handle, nowSeconds };
				}
			}

			if (!root3d || root3d->GetAppCulled()) {
				return;
			}
			if (!IsActorWithinThermalCone(*actor, root3d, camPos, camForward, cosHalfConeAngle)) {
				return;
			}

			const auto* faceSkinned = actor->GetFaceNodeSkinned();
			const auto* faceNode = actor->GetFaceNode();
			const auto& bipedPtr = actor->GetCurrentBiped();
			const RE::BipedAnim* biped = bipedPtr.get();

			const auto rootAddr = reinterpret_cast<std::uintptr_t>(root3d);
			const auto faceAddr =
				reinterpret_cast<std::uintptr_t>(faceSkinned) ^
				(reinterpret_cast<std::uintptr_t>(faceNode) * 0x9e3779b97f4a7c15ull);
			const auto bipedAddr = reinterpret_cast<std::uintptr_t>(biped);
			std::uint64_t bipedSignature = 0;
			if (biped) {
				for (std::size_t slotIdx = 0; slotIdx < std::to_underlying(RE::BIPED_OBJECT::kTotal); ++slotIdx) {
					const auto cloneAddr = reinterpret_cast<std::uintptr_t>(biped->object[slotIdx].partClone.get());
					if (cloneAddr) {
						bipedSignature ^= (cloneAddr + 0x9e3779b97f4a7c15ull + (bipedSignature << 6) + (bipedSignature >> 2)) ^
						                  (slotIdx * 0x1000193ull);
					}
				}
			}

			const bool structureChanged =
				(cached.rootAddr != rootAddr) ||
				(cached.faceAddr != faceAddr) ||
				(cached.bipedAddr != bipedAddr) ||
				(cached.bipedSignature != bipedSignature);
			if (structureChanged || cached.incompleteRead || (nowSeconds - cached.lastWalkSeconds) >= 0.35) {
				cached.rootAddr = rootAddr;
				cached.faceAddr = faceAddr;
				cached.bipedAddr = bipedAddr;
				cached.bipedSignature = bipedSignature;
				cached.lastWalkSeconds = nowSeconds;
				cached.profile = ClassifyActor(*actor, root3d);
				cached.geometries.clear();
				CollectActorMeshes(*actor, root3d, cached);
			}

			++snap->trackedActorCount;
			snap->keepAliveRefs.emplace_back(root3d);
			cached.incompleteRead = false;

			for (const auto& entry : cached.geometries) {
				const RE::BSGeometry* geom = entry.geom.get();
				if (!geom || geom->GetAppCulled()) {
					continue;
				}
				const std::uint8_t partStencil = ResolvePartStencil(baseStencil, entry.role, weaponStencil);
				snap->keepAliveRefs.emplace_back(const_cast<RE::BSGeometry*>(geom));
				snap->byGeometry.push_back({ reinterpret_cast<std::uintptr_t>(geom), partStencil });
				if (geom->rendererData) {
					snap->byRenderer.push_back({ reinterpret_cast<std::uintptr_t>(geom->rendererData), partStencil });
				}
				if (Compat::IsActorGeometryStreaming(geom)) {
					cached.incompleteRead = true;
				}

				m_tempSpans.clear();
				Compat::ExtractActorThermalSpans(geom, m_tempSpans);
				ID3D11Buffer* primaryVb = nullptr;
				ID3D11Buffer* primaryVbPaired = nullptr;
				std::uint32_t primaryVbOff = 0;
				std::uint32_t primaryVbSize = 0;
				ID3D11Buffer* primaryIb = nullptr;
				ID3D11Buffer* primaryIbPaired = nullptr;
				std::uint32_t primaryIbOff = 0;
				std::uint32_t primaryIbSize = 0;

				for (const auto& sp : m_tempSpans) {
					if (!sp.indexBuffer || (!sp.vertexBuffer && !sp.isDynamic) || sp.indexByteSize < 6u) {
						continue;
					}
					ID3D11Buffer* pairedIb = ResolvePairedD3DBuffer(sp.indexBuffer);
					ID3D11Buffer* pairedVb = ResolvePairedD3DBuffer(sp.vertexBuffer);

					if (!primaryIb) {
						primaryIb = sp.indexBuffer;
						primaryIbPaired = pairedIb;
						primaryIbOff = sp.indexByteOffset;
						primaryIbSize = sp.indexByteSize;
						primaryVb = sp.vertexBuffer;
						primaryVbPaired = pairedVb;
						primaryVbOff = sp.vertexByteOffset;
						primaryVbSize = sp.vertexByteSize;
					}

					auto pushIbRange = [&](ID3D11Buffer* targetIb, ID3D11Buffer* targetVb) {
						auto& vec = snap->byIndexBuffer[targetIb];
						vec.push_back(ThermalDrawRange{
							targetVb,
							sp.indexByteOffset,
							sp.indexByteSize,
							sp.indexCount,
							sp.vertexByteOffset,
							sp.vertexByteSize,
							sp.vertexStride,
							sp.numVertices,
							sp.isSkinned,
							sp.isDynamic,
							partStencil
						});
					};
					pushIbRange(sp.indexBuffer, sp.vertexBuffer);
					if (pairedVb) {
						pushIbRange(sp.indexBuffer, pairedVb);
					}
					if (pairedIb) {
						pushIbRange(pairedIb, sp.vertexBuffer);
						if (pairedVb) {
							pushIbRange(pairedIb, pairedVb);
						}
					}

					if (sp.vertexBuffer && sp.vertexByteSize > 0u) {
						snap->byVertexRange.push_back({ sp.vertexBuffer, sp.vertexByteOffset, sp.vertexByteSize, partStencil });
						if (pairedVb) {
							snap->byVertexRange.push_back({ pairedVb, sp.vertexByteOffset, sp.vertexByteSize, partStencil });
						}
					}

					if (partStencil >= kStencilActorWeaponMin) {
						++snap->trackedRangeCount;
					}
				}

				m_tempCmdSpans.clear();
				Compat::ExtractActorCommandBufferSpans(geom, m_tempCmdSpans);
				for (const auto& cs : m_tempCmdSpans) {
					snap->commandSpans.push_back(ThermalCommandSpan{
						cs.begin,
						cs.end,
						primaryVb,
						primaryVbPaired,
						primaryVbOff,
						primaryVbSize,
						primaryIb,
						primaryIbPaired,
						primaryIbOff,
						primaryIbSize,
						partStencil
					});
				}
				if (partStencil >= kStencilActorWeaponMin) {
					++snap->trackedMeshCount;
				}
			}
		};

		auto visitList = [&](const RE::BSTArray<RE::ActorHandle>& handles) {
			for (const auto& handle : handles) {
				if (const auto actorPtr = handle.get(); actorPtr) {
					visitActor(actorPtr.get(), handle);
				}
			}
		};

		visitList(lists->highActorHandles);
		visitList(lists->middleHighActorHandles);
		visitList(lists->middleLowActorHandles);
		visitList(lists->lowActorHandles);

		// Also revisit recently-killed cooling ragdolls that left ProcessLists while still rendered.
		std::vector<std::pair<std::uint32_t, RE::ActorHandle>> missingHandles;
		for (const auto& [id, tracked] : m_trackedHandles) {
			if (std::find(visitedFormIds.begin(), visitedFormIds.end(), id) == visitedFormIds.end()) {
				missingHandles.emplace_back(id, tracked.handle);
			}
		}
		for (const auto& [id, handle] : missingHandles) {
			if (const auto actorPtr = handle.get(); actorPtr && actorPtr->IsDead(false)) {
				visitActor(actorPtr.get(), handle);
			}
		}

		// Sort and deduplicate pointer-to-stencil maps (flag conflicting duplicates if any)
		auto dedupPtrMap = [](std::vector<ThermalPtrStencil>& vec) {
			std::sort(vec.begin(), vec.end());
			std::size_t outIdx = 0;
			for (std::size_t i = 0; i < vec.size();) {
				auto merged = vec[i];
				std::size_t j = i + 1;
				while (j < vec.size() && vec[j].key == merged.key) {
					if (ConflictingSharedStencils(merged.stencil, vec[j].stencil)) {
						merged.stencil = kStencilAmbiguousShared;
					} else if (merged.stencil != kStencilAmbiguousShared) {
						merged.stencil = std::max(merged.stencil, vec[j].stencil);
					}
					++j;
				}
				vec[outIdx++] = merged;
				i = j;
			}
			vec.resize(outIdx);
		};
		dedupPtrMap(snap->byGeometry);
		dedupPtrMap(snap->byRenderer);

		{
			auto& vvec = snap->byVertexRange;
			std::sort(vvec.begin(), vvec.end());
			std::size_t outIdx = 0;
			for (std::size_t i = 0; i < vvec.size();) {
				auto merged = vvec[i];
				std::size_t j = i + 1;
				while (j < vvec.size() && vvec[j].buffer == merged.buffer && vvec[j].offset == merged.offset) {
					merged.size = std::max(merged.size, vvec[j].size);
					if (ConflictingSharedStencils(merged.stencil, vvec[j].stencil)) {
						merged.stencil = kStencilAmbiguousShared;
					} else if (merged.stencil != kStencilAmbiguousShared) {
						merged.stencil = std::max(merged.stencil, vvec[j].stencil);
					}
					++j;
				}
				vvec[outIdx++] = merged;
				i = j;
			}
			vvec.resize(outIdx);
		}
		std::sort(snap->commandSpans.begin(), snap->commandSpans.end());

		m_trackedMeshes.store(snap->trackedMeshCount, std::memory_order_relaxed);
		m_trackedRanges.store(snap->trackedRangeCount, std::memory_order_relaxed);
		{
			std::lock_guard lock(m_snapshotMutex);
			m_latestSnapshot = snap;
		}
		return snap;
	}
}
