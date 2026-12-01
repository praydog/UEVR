cbuffer C : register(b0) {
    uint4 eye0;   
    uint4 eye1;
    uint phase;   
    uint thr8;    
    uint cap;     
    uint allow;   
    uint frame;
    uint srgb;    
    uint pad1, pad2;
};

Texture2D<float4> src : register(t0);
RWByteAddressBuffer S : register(u0);

static const uint GRID_X = 64;
static const uint GRID_Y = 24;
static const uint MAGIC_S = 0xAC8CB5E1u;
static const uint MAGIC_P = 0xAC8CB9B0u;

uint max8_at(uint4 r, uint gx, uint gy) {
    uint w = max(r.z - r.x, 1u), h = max(r.w - r.y, 1u);
    uint x = r.x + min((uint)(((2 * gx + 1) * w) / (2 * GRID_X)), w - 1);
    uint y = r.y + min((uint)(((2 * gy + 1) * h) / (2 * GRID_Y)), h - 1);
    float3 c = src.Load(int3(x, y, 0)).rgb;
    float m = saturate(max(c.r, max(c.g, c.b)));
    if (srgb != 0) {
        m = m <= 0.0031308 ? m * 12.92 : 1.055 * pow(m, 1.0 / 2.4) - 0.055;
    }
    return (uint)(m * 255.0 + 0.5);
}

[numthreads(64, 1, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    if (phase == 1) {
        if (tid.x != 0) return;
        uint m = S.Load(2 * 4);
        uint run = S.Load(3 * 4);
        uint black = m <= thr8 ? 1u : 0u;
        run = black ? min(run + 1, 0x00ffffffu) : 0u;
        uint hold = (black && allow != 0 && cap != 0 && run <= cap) ? 1u : 0u;
        S.Store(0, hold);
        S.Store(4, 0u);
        S.Store(2 * 4, 0u);
        S.Store(3 * 4, run);
        S.Store(4 * 4, frame);
        S.Store(5 * 4, black);
        S.Store(6 * 4, hold);
        S.Store(7 * 4, m);
        S.Store(8 * 4, S.Load(8 * 4) + hold);
        S.Store(9 * 4, S.Load(9 * 4) + black);
        S.Store(10 * 4, (black && !hold) ? 1u : 0u);
        S.Store(11 * 4, GRID_X * GRID_Y * 2);
        S.Store(12 * 4, MAGIC_S);
        return;
    }

    uint mx = 0, sum = 0;
    for (uint gy = 0; gy < GRID_Y; ++gy) {
        uint a = max8_at(eye0, tid.x, gy);
        uint b = max8_at(eye1, tid.x, gy);
        mx = max(mx, max(a, b));
        sum += a + b;
    }

    uint old;
    if (phase == 0) {
        S.InterlockedMax(2 * 4, mx, old);
    } else {
        S.InterlockedMax(1 * 4, mx, old);
        S.InterlockedAdd(2 * 4, sum, old);
        if (tid.x == 0) {
            S.Store(0, frame);
            S.Store(3 * 4, GRID_X * GRID_Y * 2);
            S.Store(4 * 4, MAGIC_P);
        }
    }
}

float4 vs_main(uint vid : SV_VertexID) : SV_Position {
    return float4((vid == 1) ? 3.0 : -1.0, (vid == 2) ? -3.0 : 1.0, 0.0, 1.0);
}

float4 ps_main(float4 pos : SV_Position) : SV_Target {
    return src.Load(int3((int2)pos.xy, 0));
}
