Texture2D<float4> tex : register(t0);   // BGRA path (YUY2 sources)
Texture2D<float> texY : register(t1);   // NV12 luma plane
Texture2D<float2> texUV : register(t2); // NV12 chroma plane (U in .x, V in .y)
SamplerState smp : register(s0);

cbuffer cb : register(b0) {
    float4 blackKey; // x = threshold, y = softness
    float4 extra;    // x = output alpha
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = p;
    return o;
}

// Keys pure black out of an already-linear RGB triple.
float4 keyBlack(float3 c) {
    float lum = dot(c, float3(0.299, 0.587, 0.114));
    float a = smoothstep(blackKey.x - blackKey.y, blackKey.x, lum) * extra.x;
    if (a <= 0)
        return float4(0, 0, 0, 0);
    return float4(c * a, a);
}

float4 PSMain(VSOut i) : SV_Target {
    return keyBlack(tex.Sample(smp, i.uv).rgb);
}

// BT.601 limited range, matching the integer coefficients the CPU path used
// (298/256, 409/256, 100/256, 208/256, 516/256).
float4 PSMainNV12(VSOut i) : SV_Target {
    float y = texY.Sample(smp, i.uv).x;
    float2 uv = texUV.Sample(smp, i.uv).xy - 0.5;
    float c = 1.1640625 * (y - 0.0625);
    float3 rgb = float3(c + 1.59765625 * uv.y,
                        c - 0.390625 * uv.x - 0.8125 * uv.y,
                        c + 2.015625 * uv.x);
    return keyBlack(saturate(rgb));
}
