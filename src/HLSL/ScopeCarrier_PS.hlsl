#include "ScopeCommon.hlsli"

// Dedicated Pixel Shader for captured game 3D weapon carrier meshes when local UV masking is not enabled.
// Declares only SV_POSITION so it links with every possible game VS permutation without TEXCOORD0 register-mask mismatch.
float4 main(float4 svPos : SV_POSITION) : SV_Target
{
	if ((g_Flags & FTS_FLAG_ENABLE_MERGE) == 0u)
	{
		discard;
	}

	const float fadeAlpha = saturate(g_TransitionAlpha);
	if (fadeAlpha <= 1e-4f)
	{
		discard;
	}

	return Evaluate3DLensGlassPixel(svPos.xy, fadeAlpha);
}
