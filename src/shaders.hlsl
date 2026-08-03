Texture2D<float4> tex : register(t0);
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

float4 PSMain(VSOut i) : SV_Target {
    float3 c = tex.Sample(smp, i.uv).rgb;
    float lum = dot(c, float3(0.299, 0.587, 0.114));
    float a = smoothstep(blackKey.x - blackKey.y, blackKey.x, lum) * extra.x;
    if (a <= 0)
        return float4(0, 0, 0, 0);
    return float4(c * a, a);
}
