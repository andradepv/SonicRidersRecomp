#version 460
#extension GL_GOOGLE_include_directive : require
#extension GL_ARB_fragment_shader_interlock : require
#include "gs_common.glsl"
// The GS pixel pipeline, with the arithmetic of sr_gs_fast.cpp. Local memory is a buffer in the console's own
// layout, so frames, depth and textures alias each other exactly as on the GS. Writes to one pixel happen in
// drawing order through the interlock.
layout(pixel_interlock_ordered) in;
layout(constant_id = 0) const int S = 1;
layout(location = 0) flat in uint vPrim;
layout(push_constant) uniform Push { uint earlyDepth; } push;

layout(set = 0, binding = 0, scalar) coherent buffer Vram32 { uint vram32[]; };
layout(set = 0, binding = 1, scalar) coherent buffer Vram16 { uint16_t vram16[]; };
layout(set = 0, binding = 4, scalar) readonly buffer Cluts { uint cluts[]; };
layout(set = 0, binding = 5, scalar) readonly buffer Tables { uint tables[]; };
layout(set = 0, binding = 6, scalar) readonly buffer TexVram { uint texVram[]; };
layout(set = 0, binding = 7, scalar) coherent buffer Hi32 { uint hi32[]; };
layout(set = 0, binding = 8, scalar) readonly buffer TexHi32 { uint texHi32[]; };

uint st; // state index
uint sub; // sample inside the native pixel

uint expand5551(uint c) { return ((c & 0x1Fu) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9) | ((c & 0x8000u) << 16); }
ivec4 unpackColor(uint c) { return ivec4(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u, c >> 24); }

// u, v: texel; su, sv: sample inside it (only for textures drawn at the internal resolution)
uint texel(uint n, int u, int v, int su, int sv)
{
    const uint shX = states[st].shiftX, shY = states[st].shiftY;
    const uint uu = uint(u), uv = uint(v);
    const uint inPage = tables[states[st].texTable + ((uv & ((1u << shY) - 1u)) << shX) + (uu & ((1u << shX) - 1u))];
    const uint pix = inPage + states[st].level[n].base + (((uv >> shY) * states[st].level[n].stride + (uu >> shX)) << (shX + shY));
    const uint per = 5u - states[st].bitsLog2;
    const uint kind = states[st].texKind;
    uint raw;
    if (S > 1 && (states[st].flags & fTexHi) != 0u)
    {
        raw = texHi32[(pix & ((kind == 3u ? kVramWords * 2u : kVramWords) - 1u)) * uint(S * S) + uint(sv * S + su)];
        if (kind == 3u)
        {
            const bool black = (raw & 0xF8F8F8u) == 0u;
            const uint a = (raw & 0x80000000u) != 0u ? states[st].texa >> 8 : (states[st].flags & fAem) != 0u && black ? 0u : states[st].texa & 255u;
            return (raw & 0xFFFFFFu) | (a << 24);
        }
    }
    else
    {
        raw = texVram[(pix >> per) & (kVramWords - 1u)];
        if (kind == 3u)
            raw = (raw >> ((pix & 1u) << 4)) & 0xFFFFu;
    }
    if (kind == 1u)
        return raw;
    if (kind == 0u)
        return cluts[states[st].clut + ((raw >> (((pix & ((1u << per) - 1u)) << states[st].bitsLog2) + states[st].bitOffset)) & states[st].valueMask)];
    uint rgb = raw & 0xFFFFFFu;
    bool high = false;
    if (kind == 3u)
    {
        rgb = expand5551(raw) & 0xFFFFFFu;
        high = (raw & 0x8000u) != 0u;
    }
    const uint ta0 = states[st].texa & 255u, ta1 = states[st].texa >> 8;
    const uint low = (states[st].flags & fAem) != 0u && rgb == 0u ? 0u : ta0;
    return rgb | ((high ? ta1 : low) << 24);
}
int wrap(int c, ivec4 w) { return clamp((c & w.x) | w.y, w.z, w.w); }
ivec4 mixStep(ivec4 a, ivec4 b, int f) { return a + (((b - a) * f) >> 4); }

ivec4 sampleTexture(uint n, vec2 t)
{
    const bool hi = S > 1 && (states[st].flags & fTexHi) != 0u;
    const ivec4 wu = states[st].level[n].u, wv = states[st].level[n].v;
    if (hi)
    {
        // The texture was drawn at the internal resolution: sample that, with the same texel centres.
        if ((states[st].flags & fLinear) == 0u)
        {
            const ivec2 h = ivec2(floor(t * float(S)));
            const ivec2 b = ivec2(floor(vec2(h) / float(S)));
            return unpackColor(texel(n, wrap(b.x, wu), wrap(b.y, wv), h.x - b.x * S, h.y - b.y * S));
        }
        const vec2 c = (t - 0.5) * float(S);
        const ivec2 h0 = ivec2(floor(c)), h1 = h0 + 1;
        const ivec2 f = ivec2((c - vec2(h0)) * 16.0);
        const ivec2 b0 = ivec2(floor(vec2(h0) / float(S))), b1 = ivec2(floor(vec2(h1) / float(S)));
        const ivec2 s0 = h0 - b0 * S, s1 = h1 - b1 * S;
        const int u0 = wrap(b0.x, wu), u1 = wrap(b1.x, wu), v0 = wrap(b0.y, wv), v1 = wrap(b1.y, wv);
        return mixStep(mixStep(unpackColor(texel(n, u0, v0, s0.x, s0.y)), unpackColor(texel(n, u1, v0, s1.x, s0.y)), f.x),
                       mixStep(unpackColor(texel(n, u0, v1, s0.x, s1.y)), unpackColor(texel(n, u1, v1, s1.x, s1.y)), f.x), f.y);
    }
    if ((states[st].flags & fLinear) == 0u)
        return unpackColor(texel(n, wrap(int(t.x), wu), wrap(int(t.y), wv), 0, 0));
    precise vec2 c = t - 0.5;
    const ivec2 i = ivec2(floor(c));
    precise vec2 w = (c - vec2(i)) * 16.0;
    const ivec2 f = ivec2(w);
    const int u0 = wrap(i.x, wu), u1 = wrap(i.x + 1, wu), v0 = wrap(i.y, wv), v1 = wrap(i.y + 1, wv);
    return mixStep(mixStep(unpackColor(texel(n, u0, v0, 0, 0)), unpackColor(texel(n, u1, v0, 0, 0)), f.x),
                   mixStep(unpackColor(texel(n, u0, v1, 0, 0)), unpackColor(texel(n, u1, v1, 0, 0)), f.x), f.y);
}

ivec4 combine(ivec4 v, ivec4 t)
{
    const bool tcc = (states[st].flags & fTcc) != 0u;
    const ivec3 m = (t.rgb * v.rgb) >> 7;
    switch (states[st].tfx)
    {
    case 0u: return min(ivec4(m, tcc ? (t.a * v.a) >> 7 : v.a), 255);
    case 2u: return min(ivec4(m + v.a, tcc ? t.a + v.a : v.a), 255);
    case 3u: return min(ivec4(m + v.a, tcc ? t.a : v.a), 255);
    default: return ivec4(t.rgb, tcc ? t.a : v.a);
    }
}

uint read16(uint p) { return S > 1 ? hi32[(p & (kVramWords * 2u - 1u)) * uint(S * S) + sub] : uint(vram16[p & (kVramWords * 2u - 1u)]); }
uint read32(uint p) { return S > 1 ? hi32[(p & (kVramWords - 1u)) * uint(S * S) + sub] : vram32[p & (kVramWords - 1u)]; }
// high: the sample's word above native resolution; v: the native pixel.
void write16(uint p, uint v, uint high)
{
    p &= kVramWords * 2u - 1u;
    if (S > 1)
        hi32[p * uint(S * S) + sub] = high;
    if (S == 1 || sub == 0u)
        vram16[p] = uint16_t(v);
}
void write32(uint p, uint v)
{
    p &= kVramWords - 1u;
    if (S > 1)
        hi32[p * uint(S * S) + sub] = v;
    if (S == 1 || sub == 0u)
        vram32[p] = v;
}

bool depthPasses(uint z, uint pix, uint ztst)
{
    if (ztst == 1u)
        return true;
    uint old = (states[st].flags & fDepth16) != 0u ? read16(pix) : read32(pix);
    if ((states[st].flags & fDepth24) != 0u)
        old &= 0xFFFFFFu;
    return ztst == 2u ? z >= old : z > old;
}
uint toUint(double v) { return v < 0.0LF ? 0u - uint(-v) : uint(v); }

void main()
{
    const uint head = prims[vPrim].state;
    st = head & ~kSprite;
    const uint flags = states[st].flags, test = states[st].test;
    const uvec2 frag = uvec2(gl_FragCoord.xy);
    const uvec2 px = S > 1 ? frag / uint(S) : frag;
    const uvec2 rest = S > 1 ? frag - px * uint(S) : uvec2(0u);
    sub = S > 1 ? rest.y * uint(S) + rest.x : 0u;
    const uint ztst = (test >> 17) & 3u;
    if (px.x < states[st].scissorX0 || px.x > states[st].scissorX1 || px.y < states[st].scissorY0 || px.y > states[st].scissorY1 || ztst == 0u)
        discard; // GLSL forbids returning before the interlock
    precise vec2 at = vec2(px);
    if (S > 1)
        at += vec2(rest) / float(S);

    const uint fShift = (flags & fFrame16) != 0u ? 6u : 5u, zShift = (flags & fDepth16) != 0u ? 6u : 5u;
    const uint fpix = states[st].frameBase + (px.y >> fShift) * states[st].frameStep + tables[states[st].frameTable + px.x] + tables[states[st].frameTable + 2048u + (px.y & ((1u << fShift) - 1u))];
    const uint zpix = states[st].depthBase + (px.y >> zShift) * states[st].depthStep + tables[states[st].depthTable + px.x] + tables[states[st].depthTable + 2048u + (px.y & ((1u << zShift) - 1u))];

    const bool sprite = (head & kSprite) != 0u;
    precise float w0 = 0.0, w1 = 0.0, w2 = 0.0;
    uint z;
    if (sprite)
        z = toUint(packDouble2x32(prims[vPrim].z[0]));
    else
    {
        const float dx = at.x - prims[vPrim].pos[4], dy = at.y - prims[vPrim].pos[5];
        w0 = ((prims[vPrim].a0 * dx + prims[vPrim].b0 * dy) * prims[vPrim].wind) * prims[vPrim].inv;
        w1 = ((prims[vPrim].a1 * dx + prims[vPrim].b1 * dy) * prims[vPrim].wind) * prims[vPrim].inv;
        w2 = (1.0 - w0) - w1;
        precise double zd = packDouble2x32(prims[vPrim].z[0]) * double(w0) + packDouble2x32(prims[vPrim].z[1]) * double(w1) + packDouble2x32(prims[vPrim].z[2]) * double(w2);
        zd += 0.5LF;
        z = toUint(zd);
    }
    // When depth only grows during the batch, a value read early can only be too low: failing it is final.
    if (push.earlyDepth != 0u && !depthPasses(z, zpix, ztst))
        discard;

    ivec4 c;
    int fog;
    if (sprite)
    {
        c = unpackColor(prims[vPrim].rgba[0]);
        fog = int(prims[vPrim].fog & 255u);
    }
    else
    {
        if ((flags & fIip) != 0u)
        {
            const vec4 c0 = vec4(unpackColor(prims[vPrim].rgba[0])), c1 = vec4(unpackColor(prims[vPrim].rgba[1])), c2 = vec4(unpackColor(prims[vPrim].rgba[2]));
            precise vec4 f = (c0 * w0 + c1 * w1) + c2 * w2;
            f += 1.0 / 128.0;
            c = clamp(ivec4(f), 0, 255);
        }
        else
            c = unpackColor(prims[vPrim].rgba[2]);
        const uint fw = prims[vPrim].fog;
        precise float ff = (float(fw & 255u) * w0 + float((fw >> 8) & 255u) * w1) + float((fw >> 16) & 255u) * w2;
        ff += 1.0 / 128.0;
        fog = clamp(int(ff), 0, 255);
    }
    if ((flags & fTme) != 0u)
    {
        precise vec2 t;
        uint n = 0u;
        if (sprite)
        {
            const vec2 t0 = vec2(prims[vPrim].stq[0], prims[vPrim].stq[1]), stepT = vec2(prims[vPrim].stq[3], prims[vPrim].stq[4]);
            const vec2 origin = vec2(prims[vPrim].pos[0], prims[vPrim].pos[1]) * 16.0;
            precise vec2 raw = t0 + stepT * (at * 16.0 - origin);
            t = (floor(raw * 2048.0 + 0.5) / 2048.0) * prims[vPrim].stq[2];
            n = uint(prims[vPrim].stq[5]);
        }
        else
        {
            const vec3 p0 = vec3(prims[vPrim].stq[0], prims[vPrim].stq[1], prims[vPrim].stq[2]);
            const vec3 p1 = vec3(prims[vPrim].stq[3], prims[vPrim].stq[4], prims[vPrim].stq[5]);
            const vec3 p2 = vec3(prims[vPrim].stq[6], prims[vPrim].stq[7], prims[vPrim].stq[8]);
            precise vec3 stq = (p0 * w0 + p1 * w1) + p2 * w2;
            float q = 1.0;
            if ((flags & fFst) != 0u)
            {
                precise vec2 uv = stq.xy + 1.0 / 64.0;
                t = S > 1 ? uv / 16.0 : vec2(ivec2(uv) & 0xFFFF) / 16.0;
            }
            else
            {
                q = stq.z;
                const float d = abs(q) > 1.0e-8 ? q : 1.0;
                precise float r = 1.0 / d;
                r = fma(fma(-d, r, 1.0), r, r); // one step to the correctly rounded reciprocal
                t = (stq.xy * r) * states[st].texSize + 1.0 / 4096.0;
            }
            for (uint i = 0u; i < states[st].mipLevels; ++i)
                n += abs(q) <= states[st].limit[i] ? 1u : 0u;
            t *= 1.0 / float(1u << n);
        }
        c = combine(c, sampleTexture(n, t));
    }
    if ((flags & fFge) != 0u)
    {
        const ivec3 fc = unpackColor(states[st].fogColor).rgb;
        c.rgb = fc + (((c.rgb - fc) * fog) >> 8);
    }

    bool wRgb = true, wAlpha = true, wDepth = true;
    if ((test & 1u) != 0u)
    {
        const int ref = int((test >> 4) & 255u);
        bool pass = true;
        switch ((test >> 1) & 7u)
        {
        case 0u: pass = false; break;
        case 1u: break;
        case 2u: pass = c.a < ref; break;
        case 3u: pass = c.a <= ref; break;
        case 4u: pass = c.a == ref; break;
        case 5u: pass = c.a >= ref; break;
        case 6u: pass = c.a > ref; break;
        case 7u: pass = c.a != ref; break;
        }
        if (!pass)
            switch ((test >> 12) & 3u)
            {
            case 0u: discard;
            case 1u: wDepth = false; break;
            case 2u: wRgb = wAlpha = false; break;
            case 3u:
                wDepth = false;
                if ((flags & fFrame32) != 0u)
                    wAlpha = false;
                break;
            }
    }

    const bool frame16 = (flags & fFrame16) != 0u, frame24 = (flags & fFrame24) != 0u;
    const uint fbmsk = states[st].fbmsk, alpha = states[st].alpha;

    beginInvocationInterlockARB();
    bool alive = depthPasses(z, zpix, ztst);
    if (alive)
    {
        const uint raw = frame16 ? read16(fpix) : read32(fpix);
        const uint dest = frame16 ? (S > 1 ? raw : expand5551(raw)) : frame24 ? (raw & 0xFFFFFFu) | 0x80000000u : raw;
        if (((test >> 14) & 1u) != 0u && !frame24)
            alive = (((frame16 && S == 1 ? raw << 16 : raw) >> 31) != 0u) == (((test >> 15) & 1u) != 0u);
        if (alive)
        {
            if ((flags & fAbe) != 0u && !((flags & fPabe) != 0u && c.a < 128))
            {
                const ivec4 d = unpackColor(dest);
                const uint as = alpha & 3u, bs = (alpha >> 2) & 3u, cs = (alpha >> 4) & 3u, ds = (alpha >> 6) & 3u;
                const int ca = cs == 0u ? c.a : cs == 1u ? d.a : int(states[st].alphaFix);
                const ivec3 none = ivec3(0);
                const ivec3 va = as == 0u ? c.rgb : as == 1u ? d.rgb : none, vb = bs == 0u ? c.rgb : bs == 1u ? d.rgb : none;
                const ivec3 vd = ds == 0u ? c.rgb : ds == 1u ? d.rgb : none;
                c.rgb = clamp((((va - vb) * ca) >> 7) + vd, 0, 255);
            }
            const ivec3 undithered = max(c.rgb - int(states[st].truncation), 0);
            if ((flags & fDither) != 0u)
            {
                const uint sh = ((px.y & 3u) * 4u + (px.x & 3u)) * 4u;
                const int v = int(((sh >= 32u ? states[st].dimx1 : states[st].dimx0) >> (sh & 31u)) & 7u);
                c.rgb = clamp(c.rgb + (v >= 4 ? v - 8 : v), 0, 255);
            }
            if ((flags & fFba) != 0u && !frame24 && wAlpha)
                c.a |= 0x80;
            uint pixel = uint(c.r) | (uint(c.g) << 8) | (uint(c.b) << 16) | (uint(c.a) << 24);
            pixel = (pixel & ~fbmsk) | (dest & fbmsk);
            if (!frame16 && !frame24 && !wAlpha)
                pixel = (pixel & 0xFFFFFFu) | (dest & 0xFF000000u);
            if (wRgb || wAlpha)
            {
                if (frame16)
                {
                    uint high = 0u;
                    if (S > 1)
                    {
                        high = uint(undithered.r) | (uint(undithered.g) << 8) | (uint(undithered.b) << 16) | (uint(c.a) << 24);
                        high = ((high & ~fbmsk) | (dest & fbmsk)) & 0x80FFFFFFu;
                    }
                    write16(fpix, ((pixel >> 3) & 0x1Fu) | ((pixel >> 6) & 0x3E0u) | ((pixel >> 9) & 0x7C00u) | ((pixel >> 16) & 0x8000u), high);
                }
                else
                    write32(fpix, frame24 ? (pixel & 0xFFFFFFu) | (raw & 0xFF000000u) : pixel);
            }
            if (wDepth && (flags & fZmask) == 0u)
            {
                if ((flags & fDepth16) != 0u)
                    write16(zpix, z, z & 0xFFFFu);
                else
                    write32(zpix, (flags & fDepth24) != 0u ? (z & 0xFFFFFFu) | (read32(zpix) & 0xFF000000u) : z);
            }
        }
    }
    endInvocationInterlockARB();
}
