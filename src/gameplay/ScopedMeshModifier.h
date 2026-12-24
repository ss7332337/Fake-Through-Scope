#pragma once

#include "foundation/ScopeConfig.h"
#include "rendering/ScopeRenderer.h"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace FTS::Gameplay
{
	// Transactional 1st-person weapon mesh modifier.
	// Records immutable baseline snapshots (AppCulled + local NiTransform) before mutating any node,
	// and guarantees atomic rollback whenever scope mode exits, side-aim engages, or weapon 3D rebuilds.
	class ScopedMeshModifier
	{
	public:
		static ScopedMeshModifier& Get() noexcept;

		// Rebind node pointers when weapon config or 1st-person 3D scene graph generation changes.
		void BindWeaponTree(
			RE::NiNode* firstPersonWeaponRoot,
			const Foundation::MeshRuleSettings& rules,
			bool allowLegacyFTSNodeAutoBind = false);

		[[nodiscard]] bool HasAutoBoundLegacyCarrier() const noexcept;
		[[nodiscard]] std::string GetAutoBoundLegacyCarrierPath() const;

		// Refresh world transforms along parent chain from bound weapon root down to anchor/carrier nodes
		// (Creation Engine skips UpdateWorldData on AppCulled subtrees such as STS ScopeAiming prior to un-culling).
		void RefreshAnchorWorldTransforms() noexcept;

		// Apply active scope mesh state (hide blockers, apply transform overrides, handle STS ScopeNormal/ScopeAiming).
		void ApplyScopeActiveState();

		// Immediately and unconditionally restore all modified nodes to their baseline snapshot.
		void RestoreBaselineState() noexcept;

		// Hover blink highlight for Visual Mesh Picker in ImGui (blinks hovered node at 4 Hz without losing baseline).
		void UpdateEditorHoverPreview(RE::NiNode* firstPersonWeaponRoot, const std::string& hoveredNodePath);

		// Build triangle-level filtered IB requests for monolithic scope sub-mesh culling (main thread).
		void BuildSubmeshFilterRequests(
			std::vector<Rendering::SubmeshFilterRequest>& out,
			const Foundation::BuiltinEyepieceSettings& builtinSettings,
			const Foundation::Vec3& camPos,
			const Foundation::Vec3& camRight,
			const Foundation::Vec3& camForward,
			const Foundation::Vec3& camUp,
			bool applyScopeCulling,
			std::string_view hoveredIslandNodePath,
			std::int32_t hoveredIslandId);

		[[nodiscard]] bool HasSubmeshCullTargets() const noexcept
		{
			std::lock_guard lock(m_mutex);
			return !m_submeshCullTargets.empty();
		}

		[[nodiscard]] RE::NiPointer<RE::BSTriShape> GetResolvedCarrierShape() const noexcept
		{
			std::lock_guard lock(m_mutex);
			return m_carrierShape;
		}
		[[nodiscard]] RE::NiPointer<RE::NiAVObject> GetResolvedAnchorNode() const noexcept
		{
			std::lock_guard lock(m_mutex);
			return m_anchorNode;
		}
		[[nodiscard]] RE::NiPointer<RE::NiAVObject> GetResolvedBuiltinAttachNode() const noexcept
		{
			std::lock_guard lock(m_mutex);
			return m_builtinAttachNode;
		}
		[[nodiscard]] bool IsApplied() const noexcept
		{
			std::lock_guard lock(m_mutex);
			return m_scopeStateApplied;
		}
		[[nodiscard]] std::uint32_t GetConfiguredHideTargetCount() const noexcept
		{
			std::lock_guard lock(m_mutex);
			return static_cast<std::uint32_t>(m_hideTargets.size());
		}
		[[nodiscard]] std::uint32_t GetCurrentlyCulledTargetCount() const noexcept
		{
			std::lock_guard lock(m_mutex);
			std::uint32_t count = 0;
			for (const auto& obj : m_hideTargets) {
				if (obj && obj->GetAppCulled()) {
					++count;
				}
			}
			return count;
		}

		// Helper using Foundation::ResolveRelativeNodePath on RE::NiAVObject hierarchy.
		[[nodiscard]] static RE::NiAVObject* ResolveNiPath(RE::NiNode* root, std::string_view relativePath) noexcept;
		[[nodiscard]] static std::string BuildNiPath(const RE::NiNode* root, const RE::NiAVObject* target);

		// 1-Click Optic Subtree Bore Punch configurator (shared by ImGui Workbench [Punch Bore] and live automation):
		// Locates the enclosing optic subtree (P-Scope / P-Optic / ScopeNormal), snaps the 3D lens disc onto the
		// rearmost ocular face & inner bore radius, and configures coaxial cylindrical bore culling across all blocking
		// sibling BSTriShapes (front objective lens, rear ocular lens, and solid inner scope tube plugs) while keeping
		// the outer 3D scope housing, turrets, and rail mounts visible.
		static bool ConfigureOpticSubtreeBorePunch(
			RE::NiNode* firstPersonWeaponRoot,
			const RE::NiAVObject* firstPersonCameraNode,
			const RE::TESObjectWEAP::InstanceData* weaponInstance,
			std::string_view clickedMeshRelPath,
			Foundation::ScopeConfig& ioConfig);

	private:
		ScopedMeshModifier() = default;

		struct NodeBaselineSnapshot
		{
			RE::NiPointer<RE::NiAVObject> node;
			RE::NiTransform originalLocal{};
			bool originalCulled{ false };
		};

		struct ResolvedTransformTarget
		{
			RE::NiPointer<RE::NiAVObject> node;
			Foundation::MeshTransformOverride rule;
		};

		struct ResolvedSubmeshCullTarget
		{
			RE::NiPointer<RE::BSTriShape> shape;
			Foundation::SubmeshCullRule rule;
		};

		void EnsureSnapshotRecorded(RE::NiAVObject* obj);
		[[nodiscard]] bool ComputeNonHoverCulledStateLocked(const RE::NiAVObject* node) const noexcept;
		void ApplyHoverBlinkLocked() noexcept;

		mutable std::recursive_mutex m_mutex;
		RE::NiPointer<RE::NiNode> m_boundWeaponRoot;
		bool m_scopeStateApplied{ false };
		bool m_respectSTS{ false };
		bool m_useBuiltinEyepiece{ false };
		bool m_autoBoundLegacyCarrier{ false };
		std::string m_autoBoundLegacyCarrierPath;

		RE::NiPointer<RE::BSTriShape> m_carrierShape;
		RE::NiPointer<RE::NiAVObject> m_anchorNode;
		RE::NiPointer<RE::NiAVObject> m_builtinAttachNode;

		std::vector<RE::NiPointer<RE::NiAVObject>> m_carrierVisibilityChain;
		std::vector<RE::NiPointer<RE::NiAVObject>> m_hideTargets;
		std::vector<ResolvedTransformTarget> m_transformTargets;
		std::vector<ResolvedSubmeshCullTarget> m_submeshCullTargets;

		// Legacy STS nodes (if present on weapon 1st-person 3D)
		RE::NiPointer<RE::NiAVObject> m_stsScopeNormal;
		RE::NiPointer<RE::NiAVObject> m_stsScopeAiming;

		// Baseline snapshots keyed by raw object pointer (held alive by NiPointer inside value)
		std::unordered_map<std::uintptr_t, NodeBaselineSnapshot> m_snapshots;

		// Hover blink state for Visual Mesh Picker & Sub-mesh Island Picker
		std::string m_hoveredPath;
		RE::NiPointer<RE::NiAVObject> m_hoveredNode;
		std::chrono::steady_clock::time_point m_hoverStartTime{};
		std::string m_hoveredIslandNodePath;
		std::int32_t m_hoveredIslandId{ -1 };
		std::chrono::steady_clock::time_point m_hoverIslandStartTime{};
	};
}
