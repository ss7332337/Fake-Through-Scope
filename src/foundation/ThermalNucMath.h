#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace FTS::Foundation::Thermal
{
	// Microbolometer NUC (Non-Uniformity Correction) Drift & Shutter Freeze FSM
	struct NucCalibrationSnapshot
	{
		float driftWeight{ 0.0f };   // [0.1] accumulated FPN stripe + corner dark-current thermal drift
		float progress{ 0.0f };      // [1.0] active NUC cycle progress (0 = idle)
		bool shutterClosed{ false }; // True while mechanical flag blocks sensor -> freeze last frame
		bool resetDriftNow{ false }; // Pulse true as shutter re-opens to flush FPN cleanly
	};

	class ThermalNucController
	{
	public:
		static constexpr std::uint64_t kTotalDurationMs = 190;
		static constexpr std::uint64_t kFreezeWindowMs = 145;
		static constexpr float kAutoNucIntervalSeconds = 42.0f;

		void Reset() noexcept
		{
			m_startTickMs = 0;
			m_lastCalibratedTickMs = 0;
			m_wasShutterClosed = false;
			m_active = false;
		}

		void Trigger(std::uint64_t nowTickMs) noexcept
		{
			if (nowTickMs == 0) {
				return;
			}
			m_startTickMs = nowTickMs;
			m_active = true;
		}

		[[nodiscard]] NucCalibrationSnapshot Evaluate(
			std::uint64_t nowTickMs,
			bool thermalActive,
			bool nucEnabled) noexcept
		{
			NucCalibrationSnapshot out{};
			if (!thermalActive) {
				Reset();
				return out;
			}
			if (m_lastCalibratedTickMs == 0 || nowTickMs < m_lastCalibratedTickMs) {
				m_lastCalibratedTickMs = nowTickMs;
			}

			const float sinceCalSec = static_cast<float>(nowTickMs - m_lastCalibratedTickMs) * 0.001f;
			out.driftWeight = std::clamp(sinceCalSec / kAutoNucIntervalSeconds, 0.0f, 1.0f);

			if (!nucEnabled) {
				out.driftWeight *= 0.25f;
				m_active = false;
				m_wasShutterClosed = false;
				return out;
			}

			if (!m_active && sinceCalSec >= kAutoNucIntervalSeconds) {
				Trigger(nowTickMs);
			}

			if (m_active && nowTickMs >= m_startTickMs) {
				const std::uint64_t elapsedMs = nowTickMs - m_startTickMs;
				if (elapsedMs < kTotalDurationMs) {
					out.progress = 1.0f - static_cast<float>(elapsedMs) / static_cast<float>(kTotalDurationMs);
					out.shutterClosed = (elapsedMs < kFreezeWindowMs);
					if (m_wasShutterClosed && !out.shutterClosed) {
						m_lastCalibratedTickMs = nowTickMs;
						out.driftWeight = 0.0f;
						out.resetDriftNow = true;
					} else if (!out.shutterClosed) {
						out.driftWeight = 0.0f;
					}
					m_wasShutterClosed = out.shutterClosed;
				} else {
					m_lastCalibratedTickMs = nowTickMs;
					out.driftWeight = 0.0f;
					m_active = false;
					m_wasShutterClosed = false;
				}
			}
			return out;
		}

	private:
		std::uint64_t m_startTickMs{ 0 };
		std::uint64_t m_lastCalibratedTickMs{ 0 };
		bool m_wasShutterClosed{ false };
		bool m_active{ false };
	};

	// LWIR Atmospheric Water-Vapor Extinction (Rain / Snow / Dense Fog)
	// Returns multiplier [1.0 . 4.5] on 8-14 um path attenuation coefficient.
	[[nodiscard]] constexpr float ComputeLwirWaterVaporExtinction(
		bool exterior,
		float precipitationWeight,
		float fogWeight) noexcept
	{
		if (!exterior) {
			return 1.0f;
		}
		const float rain = (precipitationWeight > 0.0f) ? std::min(precipitationWeight, 1.0f) : 0.0f;
		const float fog = (fogWeight > 0.0f) ? std::min(fogWeight, 1.0f) : 0.0f;
		return std::clamp(1.0f + rain * 1.95f + fog * 1.55f, 1.0f, 4.5f);
	}
}
