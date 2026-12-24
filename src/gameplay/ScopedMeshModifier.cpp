#include "gameplay/ScopedMeshModifier.h"
#include "compat/EngineCompat.h"
#include "foundation/NodePathResolver.h"
#include "foundation/StringUtils.h"

#include <cmath>

namespace FTS::Gameplay
{
	ScopedMeshModifier& ScopedMeshModifier::Get() noexcept
	{
		static ScopedMeshModifier instance;
		return instance;
	}

	namespace
	{
		bool IsDynamicWeaponFormWrapperName(std::string_view name) noexcept
		{
			// Creation Engine names the dynamic root wrapper under "Weapon" as "Weapon  (XXXXXXXX)" using runtime FormID.
			// Stripping this wrapper makes authored node paths load-order-independent and reusable across weapons.
			return name.starts_with("Weapon  ("sv) || name.starts_with("Weapon ("sv);
		}

		std::string_view StripDynamicWeaponWrapperPrefix(std::string_view path) noexcept
		{
			if (IsDynamicWeaponFormWrapperName(path)) {
				const auto slash = path.find('/');
				if (slash != std::string_view::npos) {
					return path.substr(slash + 1);
				}
			}
			return path;
		}

		bool ContainsAsciiCI(std::string_view hay, std::string_view needle) noexcept
		{
			return Foundation::ContainsIgnoreCase(hay, needle);
		}

		bool IsProtectedPeerScopeNodeName(std::string_view name) noexcept
		{
			return ContainsAsciiCI(name, "TTSNode") || ContainsAsciiCI(name, "TTSEffectShape");
		}

		bool IsOpticGroupNodeName(std::string_view name) noexcept
		{
			if (name.empty() ||
				ContainsAsciiCI(name, "Receiver") ||
				ContainsAsciiCI(name, "Mag") ||
				ContainsAsciiCI(name, "Laser") ||
				ContainsAsciiCI(name, "Barrel")) {
				return false;
			}
			return name == "P-Scope"sv ||
			       name == "P-Optic"sv ||
			       name == "ScopeNormal"sv ||
			       name == "ScopeAiming"sv ||
			       ContainsAsciiCI(name, "Scope") ||
			       ContainsAsciiCI(name, "Optic") ||
			       ContainsAsciiCI(name, "Sight");
		}
	}

	RE::NiAVObject* ScopedMeshModifier::ResolveNiPath(RE::NiNode* root, std::string_view relativePath) noexcept
	{
		if (!root || relativePath.empty()) {
			return nullptr;
		}
		auto getName = [](const RE::NiAVObject* obj) -> std::string_view {
			return obj && !obj->name.empty() ? std::string_view(obj->name.c_str(), obj->name.size()) : std::string_view{};
		};
		auto getCount = [](const RE::NiAVObject* obj) -> std::size_t {
			const auto* node = obj ? obj->IsNode() : nullptr;
			return node ? node->children.capacity() : 0u;
		};
		auto getChild = [](RE::NiAVObject* obj, std::size_t idx) -> RE::NiAVObject* {
			auto* node = obj ? obj->IsNode() : nullptr;
			return (node && idx < node->children.capacity()) ? node->children[static_cast<std::uint16_t>(idx)].get() : nullptr;
		};

		if (auto* direct = Foundation::ResolveRelativeNodePathWithOpticFallback<RE::NiAVObject>(root, relativePath, getName, getCount, getChild)) {
			if (IsProtectedPeerScopeNodeName(getName(direct))) {
				return nullptr;
			}
			return direct;
		}

		const std::string_view normalized = StripDynamicWeaponWrapperPrefix(relativePath);
		for (std::uint16_t i = 0; i < root->children.capacity(); ++i) {
			auto* child = root->children[i].get();
			auto* childNode = child ? child->IsNode() : nullptr;
			if (childNode && IsDynamicWeaponFormWrapperName(getName(childNode))) {
				if (auto* found = Foundation::ResolveRelativeNodePathWithOpticFallback<RE::NiAVObject>(childNode, normalized, getName, getCount, getChild)) {
					if (IsProtectedPeerScopeNodeName(getName(found))) {
						return nullptr;
					}
					return found;
				}
			}
		}
		return nullptr;
	}

	std::string ScopedMeshModifier::BuildNiPath(const RE::NiNode* root, const RE::NiAVObject* target)
	{
		if (!root || !target) {
			return {};
		}
		auto getParent = [](const RE::NiAVObject* obj) -> const RE::NiAVObject* {
			return obj ? obj->parent : nullptr;
		};
		auto getName = [](const RE::NiAVObject* obj) -> std::string_view {
			return obj && !obj->name.empty() ? std::string_view(obj->name.c_str(), obj->name.size()) : std::string_view{};
		};
		auto getCount = [](const RE::NiAVObject* obj) -> std::size_t {
			const auto* node = obj ? obj->IsNode() : nullptr;
			return node ? node->children.capacity() : 0u;
		};
		auto getChild = [](const RE::NiAVObject* obj, std::size_t idx) -> const RE::NiAVObject* {
			const auto* node = obj ? obj->IsNode() : nullptr;
			return (node && idx < node->children.capacity()) ? node->children[static_cast<std::uint16_t>(idx)].get() : nullptr;
		};

		const std::string fullPath = Foundation::BuildRelativeNodePath<RE::NiAVObject>(root, target, getParent, getName, getCount, getChild);
		return std::string(StripDynamicWeaponWrapperPrefix(fullPath));
	}

	bool ScopedMeshModifier::ConfigureOpticSubtreeBorePunch(
		RE::NiNode* firstPersonWeaponRoot,
		const RE::NiAVObject* firstPersonCameraNode,
		const RE::TESObjectWEAP::InstanceData* weaponInstance,
		std::string_view clickedMeshRelPath,
		Foundation::ScopeConfig& ioConfig)
	{
		if (!firstPersonWeaponRoot || clickedMeshRelPath.empty()) {
			return false;
		}

		auto* clickedObj = ResolveNiPath(firstPersonWeaponRoot, clickedMeshRelPath);
		if (!clickedObj) {
			return false;
		}

		auto& mr = ioConfig.meshRules;
		auto& be = mr.builtinEyepiece;
		mr.carrierNodePath.clear();
		ioConfig.optics.legacy2DMode = false;

		// 1. Locate enclosing optic attachment container (e.g. ScopeNormal / P-Scope / P-Optic) without climbing into P-Receiver
		RE::NiAVObject* opticRoot = nullptr;
		for (auto* cur = clickedObj->parent; cur && cur != firstPersonWeaponRoot; cur = cur->parent) {
			const std::string_view nm = !cur->name.empty() ? std::string_view(cur->name.c_str(), cur->name.size()) : std::string_view{};
			if (ContainsAsciiCI(nm, "Receiver")) {
				break;
			}
			if (IsOpticGroupNodeName(nm)) {
				opticRoot = cur;
				if (nm == "ScopeNormal"sv || nm == "ScopeAiming"sv) {
					// ScopeNormal / ScopeAiming directly groups the active scope housing & front/rear lens sub-meshes
					break;
				}
			}
		}
		if (!opticRoot) {
			opticRoot = clickedObj;
		}

		RE::NiUpdateData ud{};
		opticRoot->Update(ud);

		RE::NiAVObject* attachNode = (opticRoot != clickedObj)
			? opticRoot
			: (clickedObj->parent ? static_cast<RE::NiAVObject*>(clickedObj->parent) : static_cast<RE::NiAVObject*>(firstPersonWeaponRoot));
		be.attachNodePath = (attachNode != firstPersonWeaponRoot)
			? BuildNiPath(firstPersonWeaponRoot, attachNode)
			: std::string{};
		be.localRotation = { 0.0f, 0.0f, 0.0f };

		// 2. Establish reference optical sightline ray (live ADS camera sightline when in ADS, else _SightNode / clicked mesh axis)
		Foundation::Vec3 camPos{}, camRight{}, camFwd{}, camUp{};
		Compat::GetFirstPersonCameraBasis(firstPersonCameraNode, camPos, camRight, camFwd, camUp);
		const auto sightBasis = Foundation::ResolveWeaponSightBasisFO4(
			Compat::ToFo4Mat3(attachNode->world.rotate), camRight, camFwd, camUp);

		auto* player = RE::PlayerCharacter::GetSingleton();
		const bool inNativeAds = player &&
			(player->gunState == RE::GUN_STATE::kSighted || player->gunState == RE::GUN_STATE::kFireSighted);

		Foundation::Vec3 rayOrigin = camPos;
		Foundation::Vec3 rayDir = sightBasis.forward;
		if (inNativeAds && firstPersonCameraNode) {
			if (weaponInstance && weaponInstance->zoomData) {
				const auto& zOff = weaponInstance->zoomData->zoomData.cameraOffset;
				rayOrigin = rayOrigin + camRight * zOff.x + camFwd * zOff.y + camUp * zOff.z;
			}
			rayDir = camFwd;
		} else {
			RE::NiPoint3 anchorPt = clickedObj->world.translate;
			float anchorR = 1.5f;
			if (const auto* clickedTri = clickedObj->IsTriShape()) {
				Compat::GetTriShapeWorldBound(clickedTri, anchorPt, anchorR);
			}
			if (auto* sightNode = firstPersonWeaponRoot->GetObjectByName("_SightNode"sv)) {
				rayOrigin = {
					sightNode->world.translate.x - sightBasis.forward.x * 20.0f,
					sightNode->world.translate.y - sightBasis.forward.y * 20.0f,
					sightNode->world.translate.z - sightBasis.forward.z * 20.0f
				};
			} else {
				rayOrigin = {
					anchorPt.x - sightBasis.forward.x * 25.0f,
					anchorPt.y - sightBasis.forward.y * 25.0f,
					anchorPt.z - sightBasis.forward.z * 25.0f
				};
			}
		}

		// 3. Collect all coaxial BSTriShapes in the optic subtree
		struct SubtreeShapeInfo
		{
			RE::BSTriShape* shape{ nullptr };
			std::string relPath;
			Foundation::Vec3 worldCenter{};
			float worldRadius{ 0.0f };
			float axialDepth{ 0.0f };
			float radialDist{ 999.0f };
		};
		std::vector<SubtreeShapeInfo> coaxialShapes;

		auto collectWalk = [&](auto& self, RE::NiAVObject* obj) -> void {
			if (!obj) {
				return;
			}
			if (auto* tri = obj->IsTriShape()) {
				RE::NiPoint3 wc{};
				float wr = 0.0f;
				Compat::GetTriShapeWorldBound(tri, wc, wr);
				if (wr > 0.05f) {
					SubtreeShapeInfo info{};
					info.shape = tri;
					info.relPath = BuildNiPath(firstPersonWeaponRoot, tri);
					info.worldCenter = { wc.x, wc.y, wc.z };
					info.worldRadius = wr;
					info.radialDist = Foundation::DistancePointToRay(rayOrigin, rayDir, info.worldCenter, info.axialDepth);

					const bool isClicked = (tri == clickedObj);
					const bool intersectsAxis = (info.axialDepth > 1.0f) &&
					                            (info.radialDist <= std::max(info.worldRadius * 0.70f, 1.50f));
					if (!info.relPath.empty() && (isClicked || intersectsAxis)) {
						coaxialShapes.push_back(std::move(info));
					}
				}
				return;
			}
			if (auto* node = obj->IsNode()) {
				for (std::uint16_t i = 0; i < node->children.capacity(); ++i) {
					self(self, node->children[i].get());
				}
			}
		};
		collectWalk(collectWalk, opticRoot);

		if (coaxialShapes.empty()) {
			return false;
		}

		// 4. Identify the TRUE rear ocular eyepiece position & inner bore radius (and whether an outer 3D scope housing exists)
		const SubtreeShapeInfo* rearLensDisc = nullptr;
		const SubtreeShapeInfo* largestHousing = nullptr;
		float maxFrontExtent = 0.0f;

		for (const auto& s : coaxialShapes) {
			maxFrontExtent = std::max(maxFrontExtent, s.axialDepth + s.worldRadius);
			if (!largestHousing || s.worldRadius > largestHousing->worldRadius) {
				largestHousing = &s;
			}
			// Dedicated lens/cap disc candidate (radius 0.25 . 2.85, closely centered on the optical axis)
			if (s.worldRadius >= 0.25f && s.worldRadius <= 2.85f && s.radialDist <= 1.60f) {
				if (!rearLensDisc || s.axialDepth < rearLensDisc->axialDepth) {
					rearLensDisc = &s;
				}
			}
		}

		Foundation::Vec3 ocularWorldCenter{};
		float ocularWorldRadius = 1.45f;
		float ocularAxialDepth = 14.0f;
		bool hasOuter3DHousing = false;

		if (rearLensDisc) {
			ocularAxialDepth = rearLensDisc->axialDepth;
			ocularWorldRadius = rearLensDisc->worldRadius;
			// Project onto exact ADS sightline ray when very close (< 0.5 units) so off-axis angle in steady ADS is 0.00 deg
			if (inNativeAds && rearLensDisc->radialDist <= 0.60f) {
				ocularWorldCenter = rayOrigin + rayDir * ocularAxialDepth;
			} else {
				ocularWorldCenter = rearLensDisc->worldCenter;
			}
			hasOuter3DHousing = (largestHousing != nullptr && largestHousing->worldRadius > ocularWorldRadius * 1.8f);
		} else if (largestHousing) {
			hasOuter3DHousing = (largestHousing->worldRadius > 2.8f);
			if (largestHousing->worldRadius > 3.0f) {
				ocularAxialDepth = std::max(5.0f, largestHousing->axialDepth - largestHousing->worldRadius * 0.85f);
				ocularWorldRadius = 1.42f;
			} else {
				ocularAxialDepth = largestHousing->axialDepth;
				ocularWorldRadius = largestHousing->worldRadius;
			}
			ocularWorldCenter = (inNativeAds && largestHousing->radialDist <= 1.8f)
				? (rayOrigin + rayDir * ocularAxialDepth)
				: (largestHousing->worldCenter - rayDir * (largestHousing->worldRadius > 3.0f ? largestHousing->worldRadius * 0.85f : 0.0f));
		}

		// 5. Configure Procedural 3D Lens Disc right at the rear ocular opening
		be.enabled = true;
		// When the scope's own 3D outer housing frames the rear lens, disable the synthetic black ring so the glass fills the authentic 3D rim.
		be.showHousingRing = !hasOuter3DHousing;
		const RE::NiPoint3 localEyepiecePt = Compat::TransformWorldToLocal(
			attachNode->world,
			RE::NiPoint3{ ocularWorldCenter.x, ocularWorldCenter.y, ocularWorldCenter.z });
		be.localOffset = { localEyepiecePt.x, localEyepiecePt.y, localEyepiecePt.z };

		const float attachScale = std::max(attachNode->world.scale, 0.01f);
		be.innerRadius = std::clamp((ocularWorldRadius / attachScale) * 1.02f, 0.35f, 4.50f);
		be.outerRadius = be.innerRadius + 0.14f;
		be.tubeDepth = 1.80f;

		// Bring comfortable eye-relief distance (~8.2 units) automatically when converting distant high-power scopes to 3D PiP,
		// and ensure procedural fallback crosshair spans the full eyepiece diameter by default.
		if (inNativeAds && ocularAxialDepth > 9.5f && ioConfig.zoomData.offsetY <= 0.5f) {
			ioConfig.zoomData.enableOverwrite = true;
			ioConfig.zoomData.offsetY += std::clamp(ocularAxialDepth - 8.2f, 0.0f, 8.5f);
		}
		if (ioConfig.optics.reticleTexturePath.empty() && ioConfig.optics.reticleSize <= 4.05f) {
			ioConfig.optics.reticleSize = 14.0f;
		}

		const float forwardSpan = std::clamp((maxFrontExtent - ocularAxialDepth) + 8.0f, 28.0f, 90.0f);

		// 6. Add synchronized SubmeshCullRule across all coaxial BSTriShapes in the optic subtree
		for (const auto& s : coaxialShapes) {
			std::erase(mr.hideNodePaths, s.relPath);

			// If a front objective lens disc (e.g. r=1.60) is wider than the rear ocular lens (e.g. r=1.19),
			// scale its boreRadiusScale so of the wider front lens disc is removed.
			float radiusScale = 1.04f;
			if (s.worldRadius <= 3.0f && ocularWorldRadius > 0.1f && s.worldRadius > ocularWorldRadius) {
				radiusScale = std::clamp((s.worldRadius / ocularWorldRadius) * 1.08f, 1.04f, 2.50f);
			}

			auto existingIt = std::find_if(
				mr.submeshCullRules.begin(),
				mr.submeshCullRules.end(),
				[&](const Foundation::SubmeshCullRule& r) { return r.nodePath == s.relPath; });
			if (existingIt == mr.submeshCullRules.end()) {
				Foundation::SubmeshCullRule rule{};
				rule.nodePath = s.relPath;
				rule.enabled = true;
				rule.enableBoreCylinder = true;
				rule.syncWithBuiltinEyepiece = true;
				rule.localCenter = be.localOffset;
				rule.localAxis = { 0.0f, 1.0f, 0.0f };
				rule.boreRadius = be.innerRadius * radiusScale;
				rule.boreRadiusScale = radiusScale;
				rule.axialBack = 8.0f;
				rule.axialForward = forwardSpan;
				rule.rimNormalThreshold = 0.35f;
				mr.submeshCullRules.push_back(std::move(rule));
			} else {
				existingIt->enabled = true;
				existingIt->enableBoreCylinder = true;
				existingIt->syncWithBuiltinEyepiece = true;
				existingIt->boreRadiusScale = std::max(existingIt->boreRadiusScale, radiusScale);
				existingIt->axialForward = std::max(existingIt->axialForward, forwardSpan);
			}
		}

		return true;
	}

	void ScopedMeshModifier::EnsureSnapshotRecorded(RE::NiAVObject* obj)
	{
		if (!obj) {
			return;
		}
		const auto key = reinterpret_cast<std::uintptr_t>(obj);
		if (m_snapshots.contains(key)) {
			return;
		}
		NodeBaselineSnapshot snap{};
		snap.node.reset(obj);
		snap.originalLocal = obj->local;
		snap.originalCulled = obj->GetAppCulled();
		m_snapshots.emplace(key, std::move(snap));
	}

	namespace
	{
		RE::BSTriShape* FirstTriShapeInSubtree(RE::NiAVObject* obj) noexcept
		{
			if (!obj) {
				return nullptr;
			}
			if (auto* tri = obj->IsTriShape()) {
				return tri;
			}
			if (auto* node = obj->IsNode()) {
				for (std::uint16_t i = 0; i < node->children.capacity(); ++i) {
					if (auto* found = FirstTriShapeInSubtree(node->children[i].get())) {
						return found;
					}
				}
			}
			return nullptr;
		}

		RE::BSTriShape* FindLegacyFTSNodeCarrier(RE::NiNode* root) noexcept
		{
			if (!root) {
				return nullptr;
			}
			if (auto* exact = root->GetObjectByName("FTSNode"sv)) {
				if (auto* tri = FirstTriShapeInSubtree(exact)) {
					return tri;
				}
			}
			RE::BSTriShape* found = nullptr;
			auto walk = [&](auto& self, RE::NiAVObject* obj) -> void {
				if (!obj || found) {
					return;
				}
				if (!obj->name.empty()) {
					const std::string_view nm(obj->name.c_str(), obj->name.size());
					if (std::search(nm.begin(), nm.end(), "ftsnode", "ftsnode" + 7,
							[](char a, char b) {
								return std::tolower(static_cast<unsigned char>(a)) == b;
							}) != nm.end()) {
						if (auto* tri = FirstTriShapeInSubtree(obj)) {
							found = tri;
							return;
						}
					}
				}
				if (auto* node = obj->IsNode()) {
					for (auto& child : node->children) {
						if (child) {
							self(self, child.get());
							if (found) return;
						}
					}
				}
			};
			walk(walk, root);
			return found;
		}
	}

	bool ScopedMeshModifier::HasAutoBoundLegacyCarrier() const noexcept
	{
		std::lock_guard lock(m_mutex);
		return m_autoBoundLegacyCarrier && m_carrierShape != nullptr;
	}

	std::string ScopedMeshModifier::GetAutoBoundLegacyCarrierPath() const
	{
		std::lock_guard lock(m_mutex);
		return m_autoBoundLegacyCarrierPath;
	}

	void ScopedMeshModifier::BindWeaponTree(
		RE::NiNode* firstPersonWeaponRoot,
		const Foundation::MeshRuleSettings& rules,
		bool allowLegacyFTSNodeAutoBind)
	{
		std::lock_guard lock(m_mutex);
		UpdateEditorHoverPreview(nullptr, {});
		RestoreBaselineState();
		m_snapshots.clear();
		m_carrierVisibilityChain.clear();
		m_hideTargets.clear();
		m_transformTargets.clear();
		m_submeshCullTargets.clear();
		m_carrierShape.reset();
		m_anchorNode.reset();
		m_builtinAttachNode.reset();
		m_stsScopeNormal.reset();
		m_stsScopeAiming.reset();

		m_boundWeaponRoot.reset(firstPersonWeaponRoot);
		m_respectSTS = rules.respectSTS;
		m_useBuiltinEyepiece = rules.builtinEyepiece.enabled;
		m_autoBoundLegacyCarrier = false;
		m_autoBoundLegacyCarrierPath.clear();
		m_hoveredNode.reset();
		m_hoveredPath.clear();
		if (!firstPersonWeaponRoot) {
			return;
		}

		// 1. Carrier BSTriShape (do not cull carrier via SetAppCulled — ScopeRenderer skips it in DrawIndexed after capturing VS CBs)
		if (!rules.carrierNodePath.empty()) {
			if (auto* carrierObj = ResolveNiPath(firstPersonWeaponRoot, rules.carrierNodePath)) {
				if (auto* tri = carrierObj->IsTriShape()) {
					m_carrierShape.reset(tri);
				}
			}
		} else if (allowLegacyFTSNodeAutoBind && !rules.builtinEyepiece.enabled) {
			// Legacy v1 3D FTS_* patches place a dedicated `FTSNode` BSTriShape lens quad in the weapon NIF.
			// Auto-binding it directly enables O(1) hardware VB/IB pointer capture instead of fragile heuristics.
			if (auto* legacyCarrier = FindLegacyFTSNodeCarrier(firstPersonWeaponRoot)) {
				m_carrierShape.reset(legacyCarrier);
				m_autoBoundLegacyCarrier = true;
				m_autoBoundLegacyCarrierPath = BuildNiPath(firstPersonWeaponRoot, legacyCarrier);
				logger::info("Legacy v1 FTS auto-bound 3D lens carrier '{}'",
					m_autoBoundLegacyCarrierPath);
			}
		}

		// 2. Optical center anchor node
		if (!rules.anchorNodePath.empty()) {
			if (auto* anchorObj = ResolveNiPath(firstPersonWeaponRoot, rules.anchorNodePath)) {
				m_anchorNode.reset(anchorObj);
			}
		}
		if (!m_anchorNode) {
			if (m_autoBoundLegacyCarrier) {
				if (auto* legacyCenter = firstPersonWeaponRoot->GetObjectByName("FTS:CenterPoint"sv)) {
					m_anchorNode.reset(legacyCenter);
				} else if (m_carrierShape) {
					m_anchorNode.reset(m_carrierShape.get());
				} else {
					m_anchorNode.reset(firstPersonWeaponRoot);
				}
			} else if (m_carrierShape) {
				m_anchorNode.reset(m_carrierShape.get());
			} else if (auto* legacyCenter = firstPersonWeaponRoot->GetObjectByName("FTS:CenterPoint"sv)) {
				m_anchorNode.reset(legacyCenter);
			} else {
				m_anchorNode.reset(firstPersonWeaponRoot);
			}
		}

		// 3. Builtin 3D hollow eyepiece parent attach node
		if (!rules.builtinEyepiece.attachNodePath.empty()) {
			if (auto* attachObj = ResolveNiPath(firstPersonWeaponRoot, rules.builtinEyepiece.attachNodePath)) {
				m_builtinAttachNode.reset(attachObj);
			}
		}
		if (!m_builtinAttachNode) {
			m_builtinAttachNode = m_anchorNode;
		}

		// 4. Blocker meshes to hide during active scope ADS
		for (const auto& hidePath : rules.hideNodePaths) {
			if (auto* obj = ResolveNiPath(firstPersonWeaponRoot, hidePath)) {
				// Guard against accidentally putting carrierShape into hideNodePaths unless builtinEyepiece is replacing it.
				if (obj == m_carrierShape.get() && !rules.builtinEyepiece.enabled) {
					continue;
				}
				EnsureSnapshotRecorded(obj);
				m_hideTargets.emplace_back(obj);
			}
		}

		// 5. Local transform overrides during active scope ADS
		for (const auto& ov : rules.transformOverrides) {
			if (auto* obj = ResolveNiPath(firstPersonWeaponRoot, ov.nodePath)) {
				EnsureSnapshotRecorded(obj);
				ResolvedTransformTarget target{};
				target.node.reset(obj);
				target.rule = ov;
				m_transformTargets.push_back(std::move(target));
			}
		}

		// 5b. Triangle-level sub-mesh culling targets for monolithic merged scopes
		for (const auto& subRule : rules.submeshCullRules) {
			if (!subRule.enabled || subRule.nodePath.empty()) {
				continue;
			}
			if (auto* obj = ResolveNiPath(firstPersonWeaponRoot, subRule.nodePath)) {
				if (auto* tri = obj->IsTriShape()) {
					ResolvedSubmeshCullTarget target{};
					target.shape.reset(tri);
					target.rule = subRule;
					m_submeshCullTargets.push_back(std::move(target));
				}
			}
		}

		// 6. Legacy STS compatibility nodes (if weapon happens to have STS ScopeNormal / ScopeAiming).
		//  Prefer searching the specific optic attachment subtree containing carrier/hide targets first so weapons
		//  with multiple attachments bind the right ScopeNormal/ScopeAiming pair, and force deterministic hipfire
		//  baselines (ScopeNormal visible=false-culled, ScopeAiming hidden=true-culled) even if bound while in ADS.
		if (!m_respectSTS) {
			RE::NiAVObject* opticSearchRoot = nullptr;
			RE::NiAVObject* probe = nullptr;
			if (m_carrierShape) {
				probe = m_carrierShape.get();
			} else if (m_useBuiltinEyepiece && m_builtinAttachNode && m_builtinAttachNode.get() != firstPersonWeaponRoot) {
				probe = m_builtinAttachNode.get();
			} else if (!m_hideTargets.empty()) {
				probe = m_hideTargets.front().get();
			} else if (!m_submeshCullTargets.empty()) {
				probe = m_submeshCullTargets.front().shape.get();
			} else if (m_anchorNode && m_anchorNode.get() != firstPersonWeaponRoot) {
				probe = m_anchorNode.get();
			}

			if (probe) {
				for (auto* cur = probe; cur && cur != firstPersonWeaponRoot; cur = cur->parent) {
					const std::string_view nm = !cur->name.empty() ? std::string_view(cur->name.c_str(), cur->name.size()) : std::string_view{};
					if (nm == "P-Scope"sv || nm == "P-Optic"sv) {
						opticSearchRoot = cur;
						break;
					}
					if ((nm == "ScopeAiming"sv || nm == "ScopeNormal"sv) && cur->parent) {
						opticSearchRoot = cur->parent;
					}
				}
			} else {
				// Pure texture-signature legacy config with no configured subtree targets: allow root-level STS lookup.
				opticSearchRoot = firstPersonWeaponRoot;
			}

			auto* normal = opticSearchRoot ? opticSearchRoot->GetObjectByName("ScopeNormal"sv) : nullptr;
			auto* aiming = opticSearchRoot ? opticSearchRoot->GetObjectByName("ScopeAiming"sv) : nullptr;

			// Only bind STS ScopeNormal/ScopeAiming when BOTH exist inside the resolved optic attachment subtree,
			// preventing unrelated attachments from being culled or ScopeNormal hidden without a paired ScopeAiming.
			if (normal && aiming) {
				EnsureSnapshotRecorded(normal);
				m_snapshots[reinterpret_cast<std::uintptr_t>(normal)].originalCulled = false;
				m_stsScopeNormal.reset(normal);

				EnsureSnapshotRecorded(aiming);
				m_snapshots[reinterpret_cast<std::uintptr_t>(aiming)].originalCulled = true;
				m_stsScopeAiming.reset(aiming);
			}
		}

		// 7. Record carrier / procedural-lens-attach visibility ancestor chain (e.g. ScopeAiming -> ScopeViewParts -> glass:0)
		//  so embedded STS .hkt controllers (`scopeInit`) can never leave the hollow ScopeAiming housing or carrier AppCulled during ADS.
		RE::NiAVObject* activeLeaf = nullptr;
		if (m_useBuiltinEyepiece && m_builtinAttachNode && m_builtinAttachNode.get() != firstPersonWeaponRoot) {
			activeLeaf = m_builtinAttachNode.get();
		} else if (m_carrierShape && !m_useBuiltinEyepiece) {
			activeLeaf = m_carrierShape.get();
		}
		if (activeLeaf) {
			for (RE::NiAVObject* cur = activeLeaf; cur && cur != firstPersonWeaponRoot; cur = cur->parent) {
				// Never force-uncull a node that the user explicitly put in hideNodePaths.
				const bool explicitlyHidden = std::find_if(
					m_hideTargets.begin(), m_hideTargets.end(),
					[cur](const RE::NiPointer<RE::NiAVObject>& h) { return h.get() == cur; }) != m_hideTargets.end();
				if (explicitlyHidden) {
					continue;
				}
				EnsureSnapshotRecorded(cur);
				if (cur == m_stsScopeAiming.get()) {
					m_snapshots[reinterpret_cast<std::uintptr_t>(cur)].originalCulled = true;
				}
				m_carrierVisibilityChain.emplace_back(cur);
			}
		}
	}

	void ScopedMeshModifier::RefreshAnchorWorldTransforms() noexcept
	{
		std::lock_guard lock(m_mutex);
		if (!m_boundWeaponRoot) {
			return;
		}
		auto refreshChain = [&](RE::NiAVObject* leaf) noexcept {
			if (!leaf || leaf == m_boundWeaponRoot.get()) {
				return;
			}
			RE::NiAVObject* chain[24]{};
			std::size_t depth = 0;
			for (auto* cur = leaf; cur && cur != m_boundWeaponRoot.get() && depth < std::size(chain); cur = cur->parent) {
				chain[depth++] = cur;
			}
			for (std::size_t i = depth; i > 0; --i) {
				auto* node = chain[i - 1];
				if (node && node->parent) {
					node->world = Compat::ComposeNiTransformsFO4(node->parent->world, node->local);
				}
			}
		};

		refreshChain(m_anchorNode.get());
		if (m_carrierShape.get() != m_anchorNode.get()) {
			refreshChain(m_carrierShape.get());
		}
		if (m_builtinAttachNode.get() != m_anchorNode.get() && m_builtinAttachNode.get() != m_carrierShape.get()) {
			refreshChain(m_builtinAttachNode.get());
		}
		for (const auto& subTarget : m_submeshCullTargets) {
			refreshChain(subTarget.shape.get());
		}
	}

	void ScopedMeshModifier::ApplyScopeActiveState()
	{
		std::lock_guard lock(m_mutex);
		if (!m_boundWeaponRoot) {
			return;
		}

		// 1. First switch STS ScopeNormal (hide) / ScopeAiming (show)
		bool unculledStsAiming = false;
		if (m_stsScopeNormal && m_stsScopeAiming) {
			m_stsScopeNormal->SetAppCulled(true);
			m_stsScopeAiming->SetAppCulled(false);
			unculledStsAiming = true;
		} else if (m_stsScopeAiming && !m_carrierVisibilityChain.empty()) {
			m_stsScopeAiming->SetAppCulled(false);
			unculledStsAiming = true;
		}

		// 2. Ensure the bound carrier glass / procedural attach parent groups (e.g. ScopeViewParts) are un-culled
		for (auto& anc : m_carrierVisibilityChain) {
			if (anc) {
				anc->SetAppCulled(false);
			}
		}

		// Refresh world transforms of the newly un-culled ScopeAiming subtree via Creation Engine's native Update
		// so every hollow housing mesh (Box*.sts) and carrier quad tracks 360-degree camera rotation without lag.
		if (unculledStsAiming && m_stsScopeAiming) {
			RE::NiUpdateData updateData{};
			m_stsScopeAiming->Update(updateData);
		}

		// 3. Apply local transform overrides
		for (auto& target : m_transformTargets) {
			if (!target.node) {
				continue;
			}
			const auto it = m_snapshots.find(reinterpret_cast<std::uintptr_t>(target.node.get()));
			if (it == m_snapshots.end()) {
				continue;
			}
			const auto& base = it->second.originalLocal;
			target.node->local.translate = {
				base.translate.x + target.rule.deltaTranslate[0],
				base.translate.y + target.rule.deltaTranslate[1],
				base.translate.z + target.rule.deltaTranslate[2]
			};
			target.node->local.rotate = Compat::ComposeNiRotateEulerFO4(
				base.rotate,
				target.rule.deltaRotateDeg[0],
				target.rule.deltaRotateDeg[1],
				target.rule.deltaRotateDeg[2]);
			target.node->local.scale = base.scale * target.rule.scaleMultiplier;

			RE::NiUpdateData updateData{};
			target.node->Update(updateData);
		}

		// 4. Apply user-configured hideNodePaths LAST so hidden children inside ScopeAiming (Reticle:0, ScopeFade:0, etc)
		//  always stay culled.
		for (auto& obj : m_hideTargets) {
			if (obj) {
				obj->SetAppCulled(true);
			}
		}

		m_scopeStateApplied = true;
		ApplyHoverBlinkLocked();
	}

	bool ScopedMeshModifier::ComputeNonHoverCulledStateLocked(const RE::NiAVObject* node) const noexcept
	{
		if (!node) {
			return false;
		}
		bool origCulled = node->GetAppCulled();
		if (const auto it = m_snapshots.find(reinterpret_cast<std::uintptr_t>(node)); it != m_snapshots.end()) {
			origCulled = it->second.originalCulled;
		}
		if (!m_scopeStateApplied) {
			return origCulled;
		}
		for (const auto& hidden : m_hideTargets) {
			if (hidden.get() == node) {
				return true;
			}
		}
		if (m_stsScopeNormal && m_stsScopeAiming && node == m_stsScopeNormal.get()) {
			return true;
		}
		if (node == m_stsScopeAiming.get()) {
			return false;
		}
		for (const auto& anc : m_carrierVisibilityChain) {
			if (anc.get() == node) {
				return false;
			}
		}
		return origCulled;
	}

	void ScopedMeshModifier::ApplyHoverBlinkLocked() noexcept
	{
		if (!m_hoveredNode) {
			return;
		}
		const bool baseCulled = ComputeNonHoverCulledStateLocked(m_hoveredNode.get());
		const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - m_hoverStartTime).count();
		const bool invertPhase = ((elapsedMs / 140) % 2) == 0;
		m_hoveredNode->SetAppCulled(invertPhase ? !baseCulled : baseCulled);
	}

	void ScopedMeshModifier::RestoreBaselineState() noexcept
	{
		std::lock_guard lock(m_mutex);
		if (!m_scopeStateApplied) {
			return;
		}

		for (auto& [_, snap] : m_snapshots) {
			if (!snap.node) {
				continue;
			}
			snap.node->SetAppCulled(snap.originalCulled);
			snap.node->local = snap.originalLocal;
			RE::NiUpdateData updateData{};
			snap.node->Update(updateData);
		}

		m_scopeStateApplied = false;
		ApplyHoverBlinkLocked();
	}

	void ScopedMeshModifier::UpdateEditorHoverPreview(RE::NiNode* firstPersonWeaponRoot, const std::string& hoveredNodePath)
	{
		std::lock_guard lock(m_mutex);
		// Restore previous hovered node if hover changed
		if (m_hoveredPath != hoveredNodePath) {
			if (m_hoveredNode) {
				m_hoveredNode->SetAppCulled(ComputeNonHoverCulledStateLocked(m_hoveredNode.get()));
				m_hoveredNode.reset();
			}
			m_hoveredPath = hoveredNodePath;
			if (firstPersonWeaponRoot && !hoveredNodePath.empty()) {
				if (auto* target = ResolveNiPath(firstPersonWeaponRoot, hoveredNodePath)) {
					EnsureSnapshotRecorded(target);
					m_hoveredNode.reset(target);
					m_hoverStartTime = std::chrono::steady_clock::now();
				}
			}
		}

		ApplyHoverBlinkLocked();
	}

	void ScopedMeshModifier::BuildSubmeshFilterRequests(
		std::vector<Rendering::SubmeshFilterRequest>& out,
		const Foundation::BuiltinEyepieceSettings& builtinSettings,
		const Foundation::Vec3& camPos,
		const Foundation::Vec3& camRight,
		const Foundation::Vec3& camForward,
		const Foundation::Vec3& camUp,
		bool applyScopeCulling,
		std::string_view hoveredIslandNodePath,
		std::int32_t hoveredIslandId)
	{
		std::lock_guard lock(m_mutex);
		std::size_t used = 0;
		if (!m_boundWeaponRoot || m_submeshCullTargets.empty()) {
			out.clear();
			return;
		}

		if (m_hoveredIslandNodePath != hoveredIslandNodePath || m_hoveredIslandId != hoveredIslandId) {
			m_hoveredIslandNodePath = std::string(hoveredIslandNodePath);
			m_hoveredIslandId = hoveredIslandId;
			if (hoveredIslandId >= 0 && !hoveredIslandNodePath.empty()) {
				m_hoverIslandStartTime = std::chrono::steady_clock::now();
			}
		}

		bool hoverInvertPhase = false;
		if (m_hoveredIslandId >= 0 && !m_hoveredIslandNodePath.empty()) {
			const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - m_hoverIslandStartTime).count();
			hoverInvertPhase = ((elapsedMs / 140) % 2) == 0;
		}

		const RE::NiAVObject* attachNode = m_builtinAttachNode
			? m_builtinAttachNode.get()
			: (m_anchorNode ? m_anchorNode.get() : static_cast<const RE::NiAVObject*>(m_boundWeaponRoot.get()));

		out.reserve(m_submeshCullTargets.size());
		for (const auto& target : m_submeshCullTargets) {
			if (!target.rule.enabled || !target.shape) {
				continue;
			}
			const auto binding = Compat::ExtractHardwareBinding(target.shape.get());
			if (!binding.Valid()) {
				continue;
			}

			Foundation::BoreCylinderParams bore{};
			bore.enabled = target.rule.enableBoreCylinder;
			bore.axialBack = target.rule.axialBack;
			bore.axialForward = target.rule.axialForward;
			bore.rimNormalThreshold = target.rule.rimNormalThreshold;

			if (target.rule.syncWithBuiltinEyepiece && attachNode) {
				const RE::NiPoint3 worldOrigin = Compat::TransformLocalToWorld(
					attachNode->world,
					RE::NiPoint3{
						builtinSettings.localOffset[0],
						builtinSettings.localOffset[1],
						builtinSettings.localOffset[2]
					});
				const auto sightBasis = Foundation::ResolveWeaponSightBasisFO4(
					Compat::ToFo4Mat3(attachNode->world.rotate),
					camRight,
					camForward,
					camUp,
					builtinSettings.localRotation);
				const RE::NiPoint3 worldAhead{
					worldOrigin.x + sightBasis.forward.x * 10.0f,
					worldOrigin.y + sightBasis.forward.y * 10.0f,
					worldOrigin.z + sightBasis.forward.z * 10.0f
				};
				const RE::NiPoint3 localOrigin = Compat::TransformWorldToLocal(target.shape->world, worldOrigin);
				const RE::NiPoint3 localAhead = Compat::TransformWorldToLocal(target.shape->world, worldAhead);

				bore.origin = { localOrigin.x, localOrigin.y, localOrigin.z };
				bore.axis = Foundation::Normalize({
					localAhead.x - localOrigin.x,
					localAhead.y - localOrigin.y,
					localAhead.z - localOrigin.z
				});
				const float attachScale = std::max(attachNode->world.scale, 0.01f);
				const float shapeScale = std::max(target.shape->world.scale, 0.01f);
				bore.boreRadius = std::max(
					0.05f,
					(builtinSettings.innerRadius * attachScale / shapeScale) * target.rule.boreRadiusScale);

				// Compute perspective ADS viewing-cone expansion from eye -> rear eyepiece aperture (quantized to 0.02 steps
				// so breathing micro-sway never invalidates the compiled immutable D3D11 index buffer cache).
				const Foundation::Vec3 eyeToLens{
					worldOrigin.x - camPos.x,
					worldOrigin.y - camPos.y,
					worldOrigin.z - camPos.z
				};
				const float eyeDistWorld = std::max(Foundation::Dot(eyeToLens, sightBasis.forward), 3.0f);
				const float lensRadiusWorld = builtinSettings.innerRadius * attachScale;
				const float rawConeTan = std::clamp((lensRadiusWorld * 0.96f) / eyeDistWorld, 0.0f, 0.36f);
				bore.coneTanHalfAngle = std::round(rawConeTan * 50.0f) * 0.02f;
			} else {
				bore.origin = {
					target.rule.localCenter[0],
					target.rule.localCenter[1],
					target.rule.localCenter[2]
				};
				bore.axis = Foundation::Normalize({
					target.rule.localAxis[0],
					target.rule.localAxis[1],
					target.rule.localAxis[2]
				});
				bore.boreRadius = std::max(0.05f, target.rule.boreRadius);
			}

			const bool isHoveredNode = (m_hoveredIslandId >= 0 && target.rule.nodePath == m_hoveredIslandNodePath);

			if (used == out.size()) out.emplace_back();
			auto& req = out[used++];
			req.hoverBlinkIslandId = -1;
			req.hoverBlinkInvertPhase = false;
			req.hiddenIslands.clear();
			req.hiddenTriangles.clear();
			req.protectedTriangles.clear();
			req.hoverBlinkTriangles.clear();
			req.nodePath = target.rule.nodePath;
			req.binding = binding;
			req.vbKeepAlive = binding.vertexBuffer;
			req.ibKeepAlive = binding.indexBuffer;
			if (applyScopeCulling) {
				req.bore = bore;
				req.hiddenIslands = target.rule.hiddenIslands;
				req.hiddenTriangles = target.rule.hiddenTriangles;
				req.protectedTriangles = target.rule.protectedTriangles;
				req.applyInDrawPass = true;
				if (isHoveredNode) {
					req.hoverBlinkIslandId = m_hoveredIslandId;
					req.hoverBlinkInvertPhase = hoverInvertPhase;
				}
			} else if (isHoveredNode) {
				// Hipfire hover-blink preview: blink only the hovered connected island on the unmodified hipfire weapon.
				req.bore = bore;
				req.bore.enabled = false;
				req.hoverBlinkIslandId = m_hoveredIslandId;
				req.hoverBlinkInvertPhase = hoverInvertPhase;
				req.applyInDrawPass = true;
			} else {
				// Hipfire pre-warm & UI inspection: decode islands & pre-compile ADS filtered IB without modifying hipfire draws.
				req.bore = bore;
				req.hiddenIslands = target.rule.hiddenIslands;
				req.hiddenTriangles = target.rule.hiddenTriangles;
				req.protectedTriangles = target.rule.protectedTriangles;
				req.applyInDrawPass = false;
			}
		}
		out.resize(used);
	}
}
