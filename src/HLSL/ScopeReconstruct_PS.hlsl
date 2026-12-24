#include "ScopeCommon.hlsli"

Texture2DArray<float3> g_Phases : register(t10);
Texture2DArray<float> g_Depths : register(t11);
Texture2DArray<float2> g_Velocity : register(t12);
Texture2D<float4> g_PreviousGrid : register(t13);

// Measured OG image displacement, in source pixels. Layer numbers are phase IDs.
static const float2 kPhase[8] = {
	float2(0, 3.0 / 18), float2(-0.25, -3.0 / 18), float2(0.25, 7.0 / 18), float2(-0.375, 1.0 / 18),
	float2(0.125, -5.0 / 18), float2(-0.125, 5.0 / 18), float2(0.375, -1.0 / 18), float2(-0.4375, -7.0 / 18)
};

float4 main(float4 position : SV_Position) : SV_Target
{
	int2 src = int2(position.xy * 0.5);
	int2 coord = g_Reconstruction.xy + src;
	int phase = g_Reconstruction.z;
	int count = g_Reconstruction.w;
	float side = g_TemporalRegion.z;
	float2 local = position.xy * 0.5;
	float2 samplePos = clamp(local, 0.5, side - 0.5);
	float3 base = g_HistoryTex.SampleLevel(g_SamLinearClamp, samplePos / 512.0, 0).rgb;
	if (count < 2) return float4(base, 1);

	const float3 luma = float3(0.25, 0.5, 0.25);
	float2 motion = g_Velocity.Load(int4(coord, phase, 0)) * g_ScreenSize;
	uint width, height;
	g_SceneCopyTex.GetDimensions(width, height);
	float3 current = g_SceneCopyTex.SampleLevel(g_SamLinearClamp, (g_TemporalRegion.xy + samplePos) / float2(width, height), 0).rgb;
	float2 prior = position.xy + 2 * (g_TemporalHistory.xy + motion);
	if (!(dot(motion, motion) <= 36) || any(prior < 0.5) || any(prior > 2 * g_TemporalHistory.z - 0.5))
		return float4(current, -1);

	// RT29 is current-to-previous UV without jitter. Reproject on the source
	// grid, then add the jitter of each observation exactly once.
	// Also test the actual jittered source texel. Its history can be occluded
	// even when the unjittered reconstruction point clears the silhouette.
	float depth = g_Depths.Load(int4(coord, phase, 0));
	int last = (phase + 7) & 7;
	int2 observed = coord + int2(round(motion + kPhase[last] - kPhase[phase]));
	float oldDepth = g_Depths.Load(int4(observed, last, 0));
	float4 previous = g_PreviousGrid.SampleLevel(g_SamLinearClamp, prior / 512.0, 0);
	float3 scene = g_SceneCopyTex.Load(int3(int2(g_TemporalRegion.xy) + src, 0)).rgb;
	float minY = dot(scene, luma), maxY = minY;
	const float kStillSpeedSq = 0.08 * 0.08;
	float maxSpeed = 0;
	float nearZ = depth, farZ = depth;
	float nearest = 1e9, farthest = 0;
	[unroll] for (int y = -1; y <= 1; ++y)
	{
		[unroll] for (int x = -1; x <= 1; ++x)
		{
			int2 d = int2(x, y);
			float2 v = g_Velocity.Load(int4(coord + d, phase, 0)) * g_ScreenSize;
			float2 oldV = g_Velocity.Load(int4(coord + d, last, 0)) * g_ScreenSize;
			maxSpeed = max(maxSpeed, max(dot(v, v), dot(oldV, oldV)));
			float tapZ = g_Depths.Load(int4(coord + d, phase, 0));
			float halo = g_Depths.Load(int4(coord + 2 * d, phase, 0));
			nearZ = min(nearZ, min(tapZ, halo));
			farZ = max(farZ, max(tapZ, halo));
			float oldZ = g_Depths.Load(int4(coord + d, last, 0));
			nearest = min(nearest, oldZ);
			farthest = max(farthest, oldZ);
			int2 p = clamp(src + d, 0, int(side) - 1);
			float value = dot(g_SceneCopyTex.Load(int3(int2(g_TemporalRegion.xy) + p, 0)).rgb, luma);
			minY = min(minY, value);
			maxY = max(maxY, value);
		}
	}
	bool moving = maxSpeed > kStillSpeedSq || g_TemporalRegion.w == 0;
	// Sparse alpha coverage can hide motion at the center. At a depth edge,
	// check a wider, odd-spaced stencil so it samples both dither parities.
	if (!moving && farZ - nearZ > 0.03 * depth)
	{
		float active = 0;
		[unroll] for (int sy = -1; sy <= 1; ++sy)
		{
			[unroll] for (int sx = -1; sx <= 1; ++sx)
			{
				int2 test = clamp(coord + int2(sx, sy) * 5, 0, 255);
				float2 v = g_Velocity.Load(int4(test, phase, 0)) * g_ScreenSize;
				float2 pv = g_Velocity.Load(int4(test, last, 0)) * g_ScreenSize;
				active += max(dot(v, v), dot(pv, pv)) > (0.005 * 0.005) ? 1.0 : 0.0;
			}
		}
		moving = active >= 3;
	}
	// Static subpixel edges alternate between two surfaces as jitter changes.
	// Only relax the depth test if both neighborhoods were motionless.
	bool visible = moving ? abs(oldDepth - depth) <= depth * 0.03 :
		depth >= nearest * 0.97 && depth <= farthest * 1.03;
	// A wire can disappear for one jitter phase while the camera is still.
	// Require support from an earlier phase before trusting an isolated return.
	if (!moving && !visible)
	{
		[loop] for (int j = 2; j < count; ++j)
		{
			int k = (phase - j) & 7;
			float2 v = g_Velocity.Load(int4(coord, k, 0)) * g_ScreenSize;
			if (!(dot(v, v) <= kStillSpeedSq)) break;
			[unroll] for (int y = -1; y <= 1; ++y)
			{
				[unroll] for (int x = -1; x <= 1; ++x)
				{
					float z = g_Depths.Load(int4(coord + int2(x, y), k, 0));
					nearest = min(nearest, z);
					farthest = max(farthest, z);
				}
			}
			if (depth >= nearest * 0.97 && depth <= farthest * 1.03)
			{
				visible = true;
				break;
			}
		}
	}
	if (!(depth > 0 && visible)) return float4(current, -4);
	if (moving) base = current;
	float span = maxY - minY;
	if (abs(dot(previous.rgb - current, luma)) > 0.16 + span * 0.6 ||
		abs(dot(base - current, luma)) > 0.09)
		return float4(current, -2);

	float2 sub = local - float2(src) - 0.5;
	float2 shift = 0;
	float sum = 0, weight = 0, low = 0;
	int age = 0;
	float boundary = moving ? saturate((farZ - nearZ) / depth * 5.0) : 0.0;
	float sigma = moving ? lerp(0.235, 0.28, boundary) : 0.21;
	float2 center = 0, slope = 0;
	[loop] for (int step = 0; step < count; ++step)
	{
		int i = (phase - step) & 7;
		int2 p = coord + int2(round(shift + kPhase[i]));
		float z = g_Depths.Load(int4(p, i, 0));
		float2 v = g_Velocity.Load(int4(p, i, 0)) * g_ScreenSize;
		if (moving ? !(abs(z - depth) <= depth * 0.03) : !(dot(v, v) <= kStillSpeedSq)) break;

		// Accumulate in log luminance. Each phase also contributes a slope
		// estimate for correcting uneven subpixel coverage along moving edges.
		float2 offset = sub + kPhase[i] + shift;
		float2 f = frac(offset);
		float2 a = exp(-f * f / (2 * sigma * sigma));
		float2 b = exp(-(1 - f) * (1 - f) / (2 * sigma * sigma));
		float2 norm = a + b;
		float2 g = b / norm;
		float w = norm.x * norm.y;
		int2 t = coord + int2(floor(offset));
		float4 taps = log2(0.016 + float4(
			dot(g_Phases.Load(int4(t, i, 0)), luma),
			dot(g_Phases.Load(int4(t + int2(1, 0), i, 0)), luma),
			dot(g_Phases.Load(int4(t + int2(0, 1), i, 0)), luma),
			dot(g_Phases.Load(int4(t + int2(1, 1), i, 0)), luma)));
		float2 pair = lerp(taps.xz, taps.yw, f.x);
		float2 narrow = lerp(taps.xz, taps.yw, g.x);
		sum += w * lerp(narrow.x, narrow.y, g.y);
		weight += w;
		low += lerp(pair.x, pair.y, f.y);
		center += w * (g - f);
		slope += float2(lerp(taps.y - taps.x, taps.w - taps.z, f.y), pair.y - pair.x);
		++age;
		if (moving) shift += v;
		float2 next = float2(coord) + shift;
		if (!(dot(v, v) <= 36) || any(next < 2) || any(next > 253)) break;
	}
	if (age < 4) return float4(age < count ? current : base, age < count ? -3 : age);

	float gain = moving ? lerp(0.25, 0.17, boundary) : 0.265;
	float detail = gain * ((sum - dot(center, slope / age) * 0.75) / max(weight, 1e-5) - low / age);
	float limit = min(0.18, 0.048 + span * 0.6);
	float confidence = saturate((age - 3) / 4.0) * saturate(weight / 0.95);
	float2 edge = min(local, side - local);
	confidence *= saturate((min(edge.x, edge.y) - 1) * 0.25);
	// Restore contrast from the current frame only. Do not sharpen the history.
	float3 result = saturate(base + clamp(detail, -limit, limit) * confidence);
	if (moving)
	{
		float2 uv = (g_TemporalRegion.xy + samplePos) / float2(width, height);
		float3 blur = g_SceneCopyTex.SampleLevel(g_SamLinearClamp, uv, 0, int2(1, 0)).rgb +
			g_SceneCopyTex.SampleLevel(g_SamLinearClamp, uv, 0, int2(-1, 0)).rgb +
			g_SceneCopyTex.SampleLevel(g_SamLinearClamp, uv, 0, int2(0, 1)).rgb +
			g_SceneCopyTex.SampleLevel(g_SamLinearClamp, uv, 0, int2(0, -1)).rgb;
		float boost = dot(current - 0.25 * blur, luma);
		result += clamp(lerp(0.64, 0.46, boundary) * boost, -0.032, 0.032) * confidence;
	}
	// Flat 1x footprints can hide an alternating subpixel pattern. Preserve
	// newly resolved contrast instead of pulling it back to the flat history.
	float stillLimit = min(0.055, 0.036 + span * 0.18);
	if (!moving && age == 8 && previous.a == 8 && all(abs(result - previous.rgb) < stillLimit))
		result = lerp(result, previous.rgb, 0.86);
	// Clamp moving feedback to luma and fade it out on mismatched colors.
	if (moving && previous.a >= 4)
	{
		float delta = dot(previous.rgb - result, luma);
		result += clamp(delta, -0.040, 0.040) * (0.39 + 0.27 * boundary) * (1 - smoothstep(0.025, 0.105, abs(delta)));
	}
	return float4(saturate(result), age);
}
