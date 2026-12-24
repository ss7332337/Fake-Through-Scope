#pragma once

#include "foundation/RuntimeSupport.h"
#include <cstdint>
#include <string_view>
#include <unordered_map>

namespace FTS::Compat
{
	enum class RELID : std::uint32_t
	{
		kPCUpdateMainThread = 0,
		kDrawWorld_Render_UI,
		kImageSpaceManager_RenderEffectRange,
		kUI_ScreenSpace_RenderMenus,
		kAdjustedWorldFOV,
		kAdjustedFirstPersonFOV,
		kDrawWorld1stPersonCamera,
		kBSBatchRenderer_Draw,
		kPtr_DrawWorldShadowNode,
		kRenderer_DrawTriShape,
		kRenderer_DrawTriShapeIndexed,
		kRenderer_DrawTriShapeLargeIndices,
		kRenderer_DrawInstancedTriShape,
		kRenderer_DrawDynamicTriShape,
		kRenderer_ProcessCommandBuffer,
		kCount
	};

	class RELIDManager
	{
	public:
		static RELIDManager& Get() noexcept;

		bool Initialize();

		[[nodiscard]] Foundation::RuntimeProfile GetProfile() const noexcept { return m_profile; }
		[[nodiscard]] std::string_view GetProfileName() const noexcept { return Foundation::RuntimeProfileName(m_profile); }

		[[nodiscard]] std::uint64_t GetID(RELID id) const noexcept;
		[[nodiscard]] std::uintptr_t GetAddress(RELID id) const noexcept;
		[[nodiscard]] bool HasID(RELID id) const noexcept;

	private:
		RELIDManager() = default;
		RELIDManager(const RELIDManager&) = delete;
		RELIDManager& operator=(const RELIDManager&) = delete;

		void BuildTableOG();
		void BuildTableNG();
		void BuildTableAE();

		Foundation::RuntimeProfile m_profile{ Foundation::RuntimeProfile::kUnsupported };
		std::unordered_map<RELID, std::uint64_t> m_idTable;
		bool m_initialized{ false };
	};

#define FTS_RELID(name) ::FTS::Compat::RELIDManager::Get().GetID(::FTS::Compat::RELID::name)
#define FTS_RELADDR(name) ::FTS::Compat::RELIDManager::Get().GetAddress(::FTS::Compat::RELID::name)
#define FTS_HAS_RELID(name) ::FTS::Compat::RELIDManager::Get().HasID(::FTS::Compat::RELID::name)
}
