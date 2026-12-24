#include "ScopeCommon.hlsli"

// Accumulate at 1:1 source pixels, including before external upscaling,
// without adding projection jitter or reprojecting unrelated weapon geometry.
float3 ToYCoCg(float3 c)
{
	return float3(dot(c, float3(0.25f, 0.5f, 0.25f)), (c.r - c.b) * 0.5f, (2.0f * c.g - c.r - c.b) * 0.25f);
}

float3 ToRgb(float3 c)
{
	return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

Texture2D<float> g_LinearDepth : register(t10);
Texture2D<float2> g_Motion : register(t11);

float4 CubicWeights(float t)
{
	float s = 1 - t;
	return float4(-0.5 * t * s * s, 1 - 2.5 * t * t + 1.5 * t * t * t,
		1 - 2.5 * s * s + 1.5 * s * s * s, -0.5 * s * t * t);
}

// Reconstruct on an unjittered grid. Alpha holds linear depth / 16, negative
// near motion so the next frame can identify a newly uncovered background.
float4 ResolvePreUpscale(float2 position)
{
	float scale = g_Reconstruction.z;
	float2 local = position / scale;
	float2 samplePos = local + g_Reconstruction.xy / 65536.0;
	int2 nearest = int2(floor(samplePos));
	int2 origin = int2(g_TemporalRegion.xy);
	int2 extent = int2(g_ScreenSize);
	int2 center = clamp(int2(round(g_RegionOriginUV * g_ScreenSize)) + origin + nearest, 0, extent - 1);
	float depth = g_LinearDepth.Load(int3(center, 0));
	float2 motion = g_Motion.Load(int3(center, 0)) * g_ScreenSize;
	float speedSq = dot(motion, motion);
	float spreadSq = 0;
	float dz = 0;
	[unroll] for (int j = -1; j <= 1; ++j)
	{
		[unroll] for (int i = -1; i <= 1; ++i)
		{
			int2 p = clamp(center + int2(i, j), 0, extent - 1);
			float2 v = g_Motion.Load(int3(p, 0)) * g_ScreenSize;
			speedSq = max(speedSq, dot(v, v));
			spreadSq = max(spreadSq, dot(v - motion, v - motion));
			dz = max(dz, abs(g_LinearDepth.Load(int3(p, 0)) - depth));
		}
	}
	bool moving = speedSq > 0.008 * 0.008;
	float tag = depth * (moving ? -0.0625 : 0.0625);

	// Bounded Catmull-Rom for the current observation. Restrict overshoot to
	// the four enclosing samples to avoid a bright rim on a dark silhouette.
	float2 f = frac(samplePos - 0.5);
	int2 base = int2(floor(samplePos - 0.5));
	float4 wx = CubicWeights(f.x), wy = CubicWeights(f.y);
	float3 current = 0, lo = 1, hi = 0;
	float3 average = 0;
	float variation = 0;
	const float3 luma = float3(0.25, 0.5, 0.25);
	[unroll] for (int y = 0; y < 4; ++y)
	{
		[unroll] for (int x = 0; x < 4; ++x)
		{
			int2 pixel = clamp(base + int2(x, y) - 1, 0, int(g_TemporalRegion.z) - 1);
			float3 rgb = g_SceneCopyTex.Load(int3(origin + pixel, 0)).rgb;
			current += rgb * wx[x] * wy[y];
			average += rgb * (1.0 / 16);
			float tapY = dot(rgb, luma);
			variation += tapY * tapY * (1.0 / 16);
			if (x >= 1 && x <= 2 && y >= 1 && y <= 2)
			{
				lo = min(lo, rgb);
				hi = max(hi, rgb);
			}
		}
	}
	current = clamp(current, lo, hi);
	float2 prior = (local + g_TemporalHistory.xy + motion) * scale;
	bool valid = g_TemporalRegion.w > 0 && depth > 0 && speedSq < 36 &&
		all(prior >= 0.5) && all(prior <= g_TemporalHistory.z * scale - 0.5);
	[branch] if (valid)
	{
		// Point-test each bilinear tap before mixing. A bilinear depth lookup
		// would fabricate a surface between the moving actor and the ground.
		float2 blend = frac(prior - 0.5);
		int2 start = int2(floor(prior - 0.5));
		float3 sum = 0;
		float support = 0;
		bool reactive = moving && (dz > 0.025 * depth || spreadSq > 0.04 * 0.04);
		[unroll] for (int b = 0; b < 4; ++b)
		{
			int2 d = int2(b & 1, b >> 1);
			float2 w = lerp(1 - blend, blend, float2(d));
			float4 old = g_HistoryTex.Load(int3(start + d, 0));
			bool visible = abs(abs(old.a) * 16 - depth) < 0.022 * depth;
			// Motionless wires can fall on opposite sides of a sample between phases.
			float weight = visible || (!moving && old.a > 0) ? w.x * w.y : 0;
			sum += old.rgb * weight;
			support += weight;
			reactive = reactive || (w.x * w.y > 0.01 && old.a < 0 && !moving);
		}
		float3 history = sum / max(support, 0.0001);
		// Translucency and muzzle lighting can change with no depth or motion signal.
		// Compare a common footprint so a single jittered wire won't reset the grid.
		float3 priorMean = 0;
		float priorVariation = 0;
		[unroll] for (int j = 0; j < 4; ++j)
		{
			[unroll] for (int i = 0; i < 4; ++i)
			{
				float2 tap = (base + int2(i, j) - 0.5 - g_Reconstruction.xy / 65536.0
					+ g_TemporalHistory.xy + motion) * scale;
				int2 p = clamp(int2(floor(tap)), 0, int(g_TemporalHistory.z * scale) - 1);
				float3 sampleRGB = g_HistoryTex.Load(int3(p, 0)).rgb;
				priorMean += sampleRGB * (1.0 / 16);
				float priorY = dot(sampleRGB, luma);
				priorVariation += priorY * priorY * (1.0 / 16);
			}
		}
		float meanY = dot(average, luma);
		float oldY = dot(priorMean, luma);
		float sigma = sqrt(max(0, max(variation - meanY * meanY, priorVariation - oldY * oldY)));
		float3 change = abs(average - priorMean);
		float mismatch = max(change.r, max(change.g, change.b));
		float threshold = 0.028 + 0.63 * sigma;
		float reject = smoothstep(threshold, 2.1 * threshold, mismatch);
		float2 distance = frac(samplePos) - 0.5;
		float confidence = exp2(-10 * dot(distance, distance));
		// Give a near-center observation more weight than a distant phase.
		// A motionless surface can integrate several jitter cycles.
		float feedback = 1 - (1 - g_TemporalRegion.w) * (0.16 + 1.12 * confidence);
		feedback = min(feedback, g_TemporalRegion.w + 0.10);
		if (moving)
			feedback = min(feedback, 0.90 - 0.22 * confidence);
		if (reactive)
		{
			history = clamp(history, lo, hi);
			feedback = min(feedback, 0.62 - 0.22 * confidence);
		}
		current = lerp(current, history, feedback * saturate(support) * (1 - reject));
	}
	return float4(current, tag);
}

float4 main(float4 position : SV_Position) : SV_Target
{
	[branch] if (g_TemporalHistory.w == 2) return ResolvePreUpscale(position.xy);
	int2 pixel = int2(position.xy);
	int2 center = pixel + int2(g_TemporalRegion.xy);
	float3 rgb = g_SceneCopyTex.Load(int3(center, 0)).rgb;
	float3 current = ToYCoCg(rgb);
	uint w, h;
	g_SceneCopyTex.GetDimensions(w, h);
	float3 sum = 0.0f;
	float3 sumSq = 0.0f;
	float minY = current.x;
	float maxY = current.x;
	[unroll] for (int y = -1; y <= 1; ++y)
	{
		[unroll] for (int x = -1; x <= 1; ++x)
		{
			int2 p = clamp(center + int2(x, y), 0, int2(w, h) - 1);
			float3 sampleColor = ToYCoCg(g_SceneCopyTex.Load(int3(p, 0)).rgb);
			minY = min(minY, sampleColor.x);
			maxY = max(maxY, sampleColor.x);
			sum += sampleColor;
			sumSq += sampleColor * sampleColor;
		}
	}
	float3 mean = sum / 9.0f;
	// A moving crop keeps the same source grid. Seed only newly exposed pixels.
	int2 previousPixel = pixel + g_TemporalHistory.xy;
	[branch] if (g_TemporalRegion.w <= 0.0f || any(previousPixel < 0) || any(previousPixel >= g_TemporalHistory.z))
		return float4(rgb, mean.x);

	float4 previous = g_HistoryTex.Load(int3(previousPixel, 0));
	float3 history = ToYCoCg(previous.rgb);
	float3 sigma = sqrt(max(0.0f, sumSq / 9.0f - mean * mean));
	float level = 0.20f + abs(mean.x);
	float3 radius = max(2.5f * sigma, 0.035f * level);
	// Clip along the line to the local mean to preserve hue at saturated edges.
	float3 delta = history - mean;
	float3 units = abs(delta) / radius;
	float3 clipped = mean + delta / max(1.0f, max(units.x, max(units.y, units.z)));

	// Pre-upscale pixels can oscillate across an entire high-contrast edge.
	// Judge motion against the neighborhood spread, not a fixed RGB threshold.
	float movement = abs(mean.x - previous.a) / (0.10f * level + 1.5f * sigma.x);
	float change = length(history - current) / (0.30f * level + 4.0f * length(sigma));
	float trust = 1.0f - smoothstep(0.70f, 1.40f, max(movement, change));
	// A translating edge can leave the old pixel inside the variance clip box.
	// A one-pixel step moves the 3x3 mean by 1/3 of its contrast. Require a
	// matching center change so isolated subpixel shimmer still accumulates.
	float meanDelta = mean.x - previous.a;
	float centerDelta = current.x - history.x;
	float span = maxY - minY;
	// External upscalers can composite before resolve. Keep the wider
	// envelope there, where stationary edges can jump across the full range.
	bool externalUpscaler = g_TemporalHistory.w != 0;
	float meanLimit = externalUpscaler ? 0.035f * level + 0.24f * span : 0.05f * level + 0.03f * sigma.x;
	float pixelLimit = externalUpscaler ? 0.08f * level + 0.55f * span : 0.07f * level + 0.08f * sigma.x;
	float edge = min(abs(meanDelta) / meanLimit, abs(centerDelta) / pixelLimit);
	if (meanDelta * centerDelta > 0.0f)
		trust = min(trust, 1.0f - smoothstep(1.0f, externalUpscaler ? 1.2f : 2.0f, edge));

	float feedback = g_TemporalRegion.w * trust;
	return float4(lerp(rgb, ToRgb(clipped), feedback), lerp(mean.x, previous.a, feedback));
}
