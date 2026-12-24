#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <optional>

namespace FTS::Foundation
{
	// Tracks cursor confinement bounds while the FTS ImGui workbench is open and focused,
	// preserving the game's latest requested clip rect so closing the menu restores it cleanly
	// without trapping the cursor on focus loss (Alt+Tab).
	class EditorCursor
	{
	public:
		[[nodiscard]] bool Active() const noexcept
		{
			return m_client.has_value();
		}

		void Show(const RECT& bounds, const RECT& prior, const RECT& desktop) noexcept
		{
			if (!m_client) {
				Request(::EqualRect(&prior, &desktop) ? nullptr : &prior);
			}
			m_client = bounds;
		}

		[[nodiscard]] const RECT* Bounds() const noexcept
		{
			return m_client ? &*m_client : nullptr;
		}

		void Request(const RECT* requested) noexcept
		{
			m_restore = requested ? std::optional<RECT>(*requested) : std::nullopt;
		}

		template <class Apply>
		void Hide(bool focused, const RECT& current, Apply apply)
		{
			if (m_client && ::EqualRect(&*m_client, &current)) {
				apply((focused && m_restore) ? &*m_restore : nullptr);
			}
			m_client.reset();
			m_restore.reset();
		}

	private:
		std::optional<RECT> m_client;
		std::optional<RECT> m_restore;
	};
}
