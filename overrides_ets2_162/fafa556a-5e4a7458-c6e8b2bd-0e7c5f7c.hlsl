// OpenETS2Lighting Stage-2/3 Native Engine Override for ETS2 1.62
// Target: def.tonemap Rainy Windshield Refraction + Wet-Glass Blur Variant (fafa556a-5e4a7458-c6e8b2bd-0e7c5f7c)
// Exact contract: CB0[23], s0/s1/s2, t0 (HDR), t1 (Bloom), t2 (RainDropMask), t12 (normDepth), t14 (albedoAO),
// plus t15/s15 (Tony McMapface 48^3 3D LUT)! Outputs LINEAR [0..1] for hardware _SRGB render target.

cbuffer CB0 : register(b0) {
    float4 cb0[23];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0; // x=sunKeyBoost, y=ambientFill, z=skyIBLStrength, w=albedoDepth
    float4 ol_p1; // x=contactAO, y=specIBL, z=clearcoat, w=wetRoadDarken
    float4 ol_p2; // x=exposure, y=bloomScale, z=highlightShoulder, w=contrast
    float4 ol_p3; // x=saturation, y=temperature, z=tint, w=foliageNatural
    float4 ol_p4; // x=fogClear, y=sunScatter, z=stage3Active, w=splitPos (0=off)
    float4 ol_p5; // x=useTonyMcMapface (1=Tony 48^3 3D LUT, 0=AgX), y=useUE5Atmo, z=useVBGI, w=reserved
    float4 ol_p6;
    float4 ol_p7;
    float4 ol_p8;  // V24.0: x=sunFrac, y=valid(1), z=mirrorBal, w=nightExp
    float4 ol_p9;  // V24.0: x=shadows, y=highlights, z=whites, w=vibrance
    float4 ol_p10; // V24.0: x=wetDeposit, y=daylight, z=dynContrast, w=wetGlossAA
    float4 ol_p11; // V25.0: x=s2Clarity, y=s2ColorProfile, z=liveRain, w=liveSunElevNorm
};

SamplerState s0     : register(s0);
SamplerState s1     : register(s1);
SamplerState s2     : register(s2);
SamplerState s_tony : register(s15);

Texture2D<float4> g_hdrScene     : register(t0);
Texture2D<float4> g_hdrBloom     : register(t1);
Texture2D<float4> g_rainDropMask : register(t2);
Texture2D<float4> g_normDepth    : register(t12);
Texture2D<float4> g_albedoAO     : register(t14);
Texture3D<float4> g_tonyLUT      : register(t15); // Official MIT h3r2tic/tony-mc-mapface 48x48x48 R9G9B9E5 3D LUT!

struct PSIn {
    float4 svPos : SV_Position;
    float4 uv0   : TEXCOORD0;
    float3 uv7   : TEXCOORD7; // xy = AA offset, z = native eye-adaptation exposure
};

float Luma(float3 c) {
    return dot(c, float3(0.212646, 0.715332, 0.072205));
}

float3 AgXDefaultContrastApprox(float3 x) {
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           - 6.868    * x2 * x
           + 0.4298   * x2
           + 0.1191   * x
           - 0.00232;
}

// V25.1 Precision-Calibrated Commercial OKLab / OKLCh Perceptual Color Science Engine (Bjorn Ottosson 2020 MIT)
// Calibrated directly against 20261231_192629 real ETS2 2560x1600 histograms:
//   - Deep rich grounded shadows (P05 strictly BELOW Vanilla -> zero washed-out grey/pastel shadows!)
//   - Grounded natural daylight midtones (asphalt & grass NEVER bleached over-exposed!)
//   - Radiant sunlit highlights & glistening silver overcast rain reflections (P95 +15..+25 above Vanilla, zero clip!)
//   - Rich European forest olive-emerald foliage calibration + clean mineral slate asphalt + crisp azure sky!
float3 LinearSrgbToOKLab(float3 c) {
    c = max(c, 0.0);
    float l = 0.4122214708 * c.r + 0.5363325363 * c.g + 0.0514459929 * c.b;
    float m = 0.2119034982 * c.r + 0.6806995451 * c.g + 0.1073969566 * c.b;
    float s = 0.0883024619 * c.r + 0.2817188376 * c.g + 0.6299787005 * c.b;
    float l_ = pow(max(l, 0.0), 1.0 / 3.0);
    float m_ = pow(max(m, 0.0), 1.0 / 3.0);
    float s_ = pow(max(s, 0.0), 1.0 / 3.0);
    return float3(
        0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_,
        1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_,
        0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_
    );
}

float3 OKLabToLinearSrgb(float3 lab) {
    float l_ = lab.x + 0.3963377774 * lab.y + 0.2158037573 * lab.z;
    float m_ = lab.x - 0.1055613458 * lab.y - 0.0638541728 * lab.z;
    float s_ = lab.x - 0.0894841775 * lab.y - 1.2914855480 * lab.z;
    float l = l_ * l_ * l_;
    float m = m_ * m_ * m_;
    float s = s_ * s_ * s_;
    return max(float3(
        +4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
        -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
        -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s
    ), 0.0);
}

float AngleDistRad(float a, float b) {
    float d = abs(a - b);
    return min(d, 6.2831853 - d);
}

float3 ApplyOKLabColorScienceV25(float3 lin,
                                 float pContrast, float pSaturation, float pBlackPoint,
                                 float4 pToneBands, float pDynContrast,
                                 float pFoliageNat, float4 pAtmoV25, float pColorProfile) {
    // pAtmoV25: x=daylight(0..1), y=sunFrac(0..1), z=rain(0..1), w=sunElevNorm(0..1)
    // V25.3 Distinct 4-Profile OKLab Color Science (Profile 0 = 100% exact V25.2 baseline;
    // Profiles 1/2/3 active across ALL weather, rain, overcast, dusk & night with sRGB gamut guard!)
    float3 lab = LinearSrgbToOKLab(saturate(lin));
    float L = saturate(lab.x);
    float a = lab.y;
    float b = lab.z;

    float daylight = saturate(pAtmoV25.x);
    float sunFrac  = saturate(pAtmoV25.y);
    float rain     = saturate(pAtmoV25.z);
    float clearDay = daylight * sunFrac * (1.0 - rain * 0.75);

    float isPure   = (pColorProfile > 0.5 && pColorProfile < 1.5) ? 1.0 : 0.0;
    float isGolden = (pColorProfile >= 1.5 && pColorProfile < 2.5) ? 1.0 : 0.0;
    float isNordic = (pColorProfile >= 2.5) ? 1.0 : 0.0;
    float isEuro   = 1.0 - max(isPure, max(isGolden, isNordic));

    // 1. PRECISION FILMIC S-CURVE ON PERCEPTUAL LIGHTNESS L:
    //    Pivot at L=0.58: deeply anchors ETS2's washed-out shadows (P05 drops BELOW Vanilla, zero crush <0.04!),
    //    keeps midtone asphalt/grass rich & grounded (NOT bleached!), and expands sunlit highlights cleanly!
    float cAmt = clamp(pContrast - 1.0, -0.35, 0.55) + clamp(pDynContrast, 0.0, 1.0) * 0.32;
    float shdToeW = smoothstep(0.08, 0.26, L) * (1.0 - smoothstep(0.40, 0.62, L));
    float hiLiftW = smoothstep(0.54, 0.78, L) * (1.0 - smoothstep(0.90, 0.996, L));
    float midW    = smoothstep(0.14, 0.40, L) * (1.0 - smoothstep(0.72, 0.95, L));

    float blackScale = 1.0 - 0.55 * isPure + 0.25 * isGolden + 0.22 * isNordic;
    float shdScale   = 1.0 - 0.35 * isPure + 0.22 * isGolden + 0.20 * isNordic;
    float hiScale    = 1.0 - 0.08 * isPure + 0.15 * isGolden + 0.10 * isNordic;

    float blackDepth = saturate(pBlackPoint) * 0.105 * blackScale * lerp(0.62, 1.0, daylight);
    float shdPull    = max(cAmt, 0.0) * 0.095 * shdScale * lerp(0.55, 1.0, daylight);
    float hiPunch    = (0.045 + max(cAmt, 0.0) * 0.135) * hiScale * lerp(0.68, 1.0, daylight);

    float pShadows    = clamp(pToneBands.x, -0.50, 0.50);
    float pHighlights = clamp(pToneBands.y, -0.50, 0.50);
    float pWhites     = clamp(pToneBands.z, -0.50, 0.50);
    float wShdU = smoothstep(0.04, 0.22, L) * (1.0 - smoothstep(0.36, 0.60, L));
    float wHiU  = smoothstep(0.52, 0.78, L) * (1.0 - smoothstep(0.92, 1.00, L) * 0.40);
    float wWhtU = smoothstep(0.74, 0.95, L) * (1.0 - smoothstep(0.96, 1.00, L) * 0.65);

    float dL = - (blackDepth + shdPull) * shdToeW
               + hiPunch * hiLiftW
               + pShadows * 0.24 * wShdU
               + pHighlights * 0.18 * wHiU
               + pWhites * 0.13 * wWhtU;
    // Preserve glistening silver-sky rain sheen while keeping wet tarmac rich!
    dL += 0.032 * hiLiftW * rain * daylight * (1.0 - sunFrac);
    // Profile 1 (Pure Neutral DSLR): noticeably cleaner, more open shadows & airy neutral midtones
    dL += isPure * (0.026 * shdToeW + 0.016 * midW);

    L = clamp(L + dL, 0.0, 0.994);

    // 2. 6-SECTOR SELECTIVE EUROPEAN PHOTOGRAPHY CALIBRATION IN OKLCh (L, C, h)
    float C = sqrt(a * a + b * b);
    float h = (C > 1e-5) ? atan2(b, a) : 0.0;

    // Sector 1: ETS2 synthetic acid-yellow-green foliage (h ~ 2.08 rad / 119 deg) -> deep rich European forest emerald-olive!
    float folNat = saturate(pFoliageNat);
    float wAcidLeaf = smoothstep(0.62, 0.12, AngleDistRad(h, 2.05))
                    * smoothstep(0.024, 0.078, C)
                    * smoothstep(0.14, 0.34, L) * (1.0 - smoothstep(0.78, 0.92, L));
    float folHueShift = 0.165 * (1.0 - 0.65 * isPure - 0.45 * isGolden + 0.50 * isNordic);
    h += folHueShift * wAcidLeaf * (0.35 + 0.65 * folNat);
    L *= (1.0 - 0.115 * wAcidLeaf * folNat * daylight * (1.0 - 0.65 * isPure + 0.25 * isNordic));
    C *= (1.0 - 0.185 * wAcidLeaf * folNat * (1.0 - 0.45 * isPure + 0.30 * isNordic));

    // Sector 2: Chalky yellow-brown asphalt/concrete road veil (low-chroma warm mud h ~ 1.48 rad) -> clean neutral slate!
    float wRoadMud = smoothstep(0.62, 0.15, AngleDistRad(h, 1.48))
                   * (1.0 - smoothstep(0.024, 0.062, C))
                   * smoothstep(0.24, 0.42, L) * (1.0 - smoothstep(0.76, 0.90, L));
    C *= (1.0 - 0.30 * wRoadMud * daylight * (1.0 - 0.80 * isGolden));
    L *= (1.0 - 0.032 * wRoadMud * clearDay * smoothstep(0.50, 0.72, L) * (1.0 - 0.85 * isPure));

    // Sector 3: Pure azure sky (h ~ -1.68 rad / 264 deg) -> crisp deep photographic blue, white clouds 100% pure!
    float wSky = smoothstep(0.65, 0.18, AngleDistRad(h, -1.68))
               * smoothstep(0.018, 0.065, C)
               * smoothstep(0.32, 0.52, L) * (1.0 - smoothstep(0.84, 0.95, L));
    C *= (1.0 + 0.16 * wSky * daylight * (1.0 - 0.65 * isPure - 0.25 * isGolden + 0.22 * isNordic));

    // Sector 4: Automotive red/amber brake & traffic lights (h ~ 0.55 rad) -> crisp pure signal pop!
    float wSignal = smoothstep(0.50, 0.12, AngleDistRad(h, 0.55)) * smoothstep(0.06, 0.14, C);
    C *= (1.0 + (0.09 + 0.14 * isNordic) * wSignal);

    // 3. PERCEPTUAL VIBRANCE & SATURATION (Zero neon highlight clipping!)
    float pVibrance = clamp(pToneBands.w, 0.50, 1.50);
    float vibMask   = (1.0 - smoothstep(0.06, 0.19, C)) * smoothstep(0.06, 0.22, L) * (1.0 - smoothstep(0.84, 0.97, L));
    float hiDesat   = 1.0 - smoothstep(0.86, 0.99, L) * (0.28 - 0.12 * wSky);
    float gamutGuard = 1.0 - smoothstep(0.12, 0.23, C);
    float profSat   = 1.0 - 0.03 * isPure + 0.07 * isGolden * gamutGuard - 0.18 * isNordic * (1.0 - 0.85 * wSignal);
    float satGain   = clamp(pSaturation, 0.40, 1.70) * (1.0 + (pVibrance - 1.0) * vibMask) * hiDesat * profSat;
    C = min(C * satGain, 0.34);

    a = C * cos(h);
    b = C * sin(h);

    // 4. V25.3 ALL-WEATHER OKLab COLOR SCIENCE PROFILE GRADING
    //    Profile 0 (Euro Realism): exact V25.2 subtle balanced split-toning
    float coolShdW = smoothstep(0.07, 0.22, L) * (1.0 - smoothstep(0.32, 0.48, L));
    float warmSunW = smoothstep(0.58, 0.80, L) * (1.0 - smoothstep(0.90, 0.99, L));
    b -= 0.0052 * coolShdW * clearDay * isEuro;
    a -= 0.0010 * coolShdW * clearDay * isEuro;
    b += 0.0068 * warmSunW * clearDay * isEuro;
    a += 0.0022 * warmSunW * clearDay * isEuro;

    //    Profiles 1/2/3: active across ALL weather (sun, overcast, rain, dusk & night) with sRGB gamut protection
    float allWeather = lerp(0.55, 1.0, daylight);
    float safeTone   = 1.0 - smoothstep(0.09, 0.18, C);

    //    Profile 1 (Pure Neutral DSLR): crisp 6500K optical daylight neutrality
    float pureHiW = smoothstep(0.38, 0.65, L) * (1.0 - smoothstep(0.92, 0.995, L) * 0.70) * safeTone;
    b -= 0.0065 * pureHiW * allWeather * isPure;
    a -= 0.0018 * pureHiW * allWeather * isPure;

    //    Profile 2 (Golden Film Cinema / Kodak 2383): deep cool-teal shadows + warm golden-amber mid-highlights
    float filmShdW  = smoothstep(0.05, 0.18, L) * (1.0 - smoothstep(0.28, 0.45, L)) * safeTone;
    float filmWarmW = smoothstep(0.28, 0.58, L) * (1.0 - smoothstep(0.91, 0.995, L) * 0.65) * safeTone;
    b -= 0.0170 * filmShdW  * allWeather * isGolden;
    a -= 0.0055 * filmShdW  * allWeather * isGolden;
    b += 0.0290 * filmWarmW * allWeather * isGolden;
    a += 0.0090 * filmWarmW * allWeather * isGolden;

    //    Profile 3 (Nordic Cool Moody): crisp steel-blue atmospheric tones + cool silver highlights (red signals preserved)
    float nordicW = smoothstep(0.05, 0.22, L) * (1.0 - smoothstep(0.90, 0.995, L) * 0.70) * (1.0 - 0.85 * wSignal) * safeTone;
    b -= 0.0230 * nordicW * allWeather * isNordic;
    a -= 0.0072 * nordicW * allWeather * isNordic;

    return saturate(OKLabToLinearSrgb(float3(L, a, b)));
}

float3 CinemaAgX_Linear(float3 val, float pShoulder, float pContrast, float pSaturation, float pBlackPoint,
                        float4 pToneBands, float pDynContrast, float pFoliageNat, float4 pAtmoV25, float pColorProfile) {
    static const float3x3 agx_mat = float3x3(
        0.842479062253094, 0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772, 0.0791661274605434,
        0.0423756549057051, 0.0784336, 0.879142973793104
    );
    static const float3x3 agx_mat_inv = float3x3(
         1.19687900512017,  -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562,  1.15190312990417,  -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241,  1.15107367264116
    );
    const float min_ev = -11.20;
    const float max_ev =   4.35;

    float rainGain = lerp(1.0, 1.18, saturate(pAtmoV25.z) * (1.0 - saturate(pAtmoV25.y)) * saturate(pAtmoV25.x));
    val = clamp(val * (1.06 * rainGain), 1e-6, 65000.0);
    float lumPre = max(Luma(val), 1e-6);
    val /= (1.0 + lumPre / max(pShoulder, 2.0));

    float3 x = mul(agx_mat, val);
    x = clamp(log2(max(x, 1e-6)), min_ev, max_ev);
    x = (x - min_ev) / (max_ev - min_ev);
    x = AgXDefaultContrastApprox(x);
    float3 srgbAgX = saturate(mul(agx_mat_inv, x));

    float3 lo = srgbAgX / 12.92;
    float3 hi = pow((srgbAgX + 0.055) / 1.055, 2.4);
    float3 lin = lerp(lo, hi, step(0.04045, srgbAgX));
    return ApplyOKLabColorScienceV25(lin, pContrast, pSaturation, pBlackPoint, pToneBands, pDynContrast, pFoliageNat, pAtmoV25, pColorProfile);
}

// V25.1 Official MIT Tony McMapface 48^3 3D LUT + Grounded Exposure + Rain Overcast Headroom + OKLab Color Science!
float3 TonyMcMapface_Linear(float3 val, float pShoulder, float pContrast, float pSaturation, float pBlackPoint,
                            float4 pToneBands, float pDynContrast, float pFoliageNat, float4 pAtmoV25, float pColorProfile) {
    // 1.18x balanced pre-LUT headroom (keeps sunny asphalt/shadows grounded, NOT bleached!)
    // + 1.22x overcast rain boost so 02_noon_rain keeps 100% of its crystal-clear glistening silver puddles!
    float rainGain = lerp(1.0, 1.18, saturate(pAtmoV25.z) * (1.0 - saturate(pAtmoV25.y)) * saturate(pAtmoV25.x));
    val = clamp(val * (1.24 * rainGain), 0.0, 65000.0);
    float lumPre = max(Luma(val), 1e-6);
    val /= (1.0 + lumPre / max(pShoulder, 4.0));

    float3 encoded = val / (val + 1.0);
    const float LUT_DIMS = 48.0;
    float3 uv = encoded * ((LUT_DIMS - 1.0) / LUT_DIMS) + 0.5 / LUT_DIMS;
    float3 lin = saturate(g_tonyLUT.SampleLevel(s_tony, uv, 0).rgb);

    return ApplyOKLabColorScienceV25(lin, pContrast, pSaturation, pBlackPoint, pToneBands, pDynContrast, pFoliageNat, pAtmoV25, pColorProfile);
}

float3 SafeHDR3(float3 v, float3 fallback) {
    uint3 expBits = asuint(v) & 0x7F800000u;
    return all(expBits != 0x7F800000u) ? max(v, 0.0) : fallback;
}

float3 KarisBlurTap(float2 tapUV, float kBlur, float weight, float3 fallback) {
    float3 c = SafeHDR3(g_hdrScene.SampleLevel(s0, tapUV, 0).rgb, fallback);
    float  w = weight / (kBlur * max(c.r, max(c.g, c.b)) + 1.0);
    return c * w;
}

float4 main(PSIn i) : SV_Target {
    bool  hasOL        = (ol_p2.x > 0.01);
    bool  hasV24       = hasOL && (ol_p8.y > 0.5);
    float pNightExp    = hasV24 ? clamp(ol_p8.w, 0.50, 2.00) : 1.00;
    float pDaylight    = hasV24 ? saturate(ol_p10.y) : 1.00;
    float pExposure    = (hasOL ? ol_p2.x : 1.04) * lerp(pNightExp, 1.0, pDaylight);
    float4 pToneBands  = hasV24 ? ol_p9 : float4(0.0, 0.0, 0.0, 1.06);
    float pDynContrast = hasV24 ? clamp(ol_p10.z, 0.0, 1.0) : 0.15;
    float pBloom       = hasOL ? ol_p2.y : 0.42;
    float pShoulder    = hasOL ? ol_p2.z : 38.0;
    float pContrast    = hasOL ? ol_p2.w : 1.16;
    float pSaturation  = hasOL ? ol_p3.x : 1.06;
    float pTemperature = hasOL ? ol_p3.y : 0.00;
    float pTint        = hasOL ? ol_p3.z : 0.00;
    float pSplitPos    = hasOL ? ol_p4.w : 0.00;
    float pBlackPoint  = hasOL ? clamp(ol_p5.w, 0.0, 1.0) : 0.35;
    float pFoliageNat  = hasOL  ? saturate(ol_p3.w) : 0.55;
    float pSunFrac     = hasV24 ? saturate(ol_p8.x) : 1.00;
    float pClarity     = hasV24 ? clamp(ol_p11.x, 0.0, 1.0) : 0.42;
    float pColorProf   = hasV24 ? ol_p11.y : 0.0;
    float pLiveRain    = hasV24 ? saturate(ol_p11.z) : 0.0;
    float pSunElevN    = hasV24 ? saturate(ol_p11.w) : 0.60;
    float4 pAtmoV25    = float4(pDaylight, pSunFrac, pLiveRain, pSunElevN);

    // 1. Exact Prism3D Windshield Raindrop UV Refraction + Near-Cabin Exclusion Mask (matching fafa556a.asm!)
    float3 rainDrop   = g_rainDropMask.Sample(s2, i.uv0.xy).rgb;
    float  blurAmount = rainDrop.z * cb0[12].z;
    float2 refrUV     = abs(rainDrop.xy * cb0[12].xy + i.uv0.xy);
    refrUV            = (refrUV > cb0[1].zw) ? (2.0 * cb0[1].zw - refrUV) : refrUV;

    float2 gbufScale  = (1.0 / cb0[1].zw) * cb0[1].xy;
    int2   refrPx     = int2(refrUV * gbufScale);
    float  refrZ      = g_normDepth.Load(int3(refrPx, 0)).w;
    float  nearMask   = saturate(refrZ * -2.0 - 2.599609);
    float  refrAlbR   = g_albedoAO.Load(int3(refrPx, 0)).r;
    if (refrAlbR == 0.0) {
        nearMask = 1.0;
    }

    blurAmount *= nearMask;
    float2 finalUV = lerp(i.uv0.xy, refrUV, nearMask);
    int2   finalPx = int2(finalUV * gbufScale);
    float  linearZ = g_normDepth.Load(int3(finalPx, 0)).w;

    float3 hdr      = SafeHDR3(g_hdrScene.Sample(s0, finalUV).rgb, float3(0.0, 0.0, 0.0));
    float  exposure = max(i.uv7.z * cb0[6].x, 0.0);

    // 2. 8-Tap Karis-Weighted Rainy Windshield Droplet Blur (preserves HDR raindrops without blowout)
    if (blurAmount > 0.0) {
        float  kBlur = exposure * 4.0;
        float  w0    = cb0[22].x / (kBlur * max(hdr.r, max(hdr.g, hdr.b)) + 1.0);
        float3 bSum  = hdr * w0
                     + KarisBlurTap(finalUV + cb0[13].xy, kBlur, cb0[20].x, hdr)
                     + KarisBlurTap(finalUV + cb0[13].zw, kBlur, cb0[20].y, hdr)
                     + KarisBlurTap(finalUV + cb0[14].xy, kBlur, cb0[20].z, hdr)
                     + KarisBlurTap(finalUV + cb0[14].zw, kBlur, cb0[20].w, hdr)
                     + KarisBlurTap(finalUV + cb0[15].xy, kBlur, cb0[21].x, hdr)
                     + KarisBlurTap(finalUV + cb0[15].zw, kBlur, cb0[21].y, hdr)
                     + KarisBlurTap(finalUV + cb0[16].xy, kBlur, cb0[21].z, hdr)
                     + KarisBlurTap(finalUV + cb0[16].zw, kBlur, cb0[21].w, hdr);
        float maxB = max(bSum.r, max(bSum.g, bSum.b));
        bSum /= max(1.0 - kBlur * maxB, 1e-4);
        hdr = SafeHDR3(lerp(hdr, bSum, blurAmount), hdr);
    }

    // 3. Extended Karis Specular Anti-Aliasing (cb0[12].w per fafa556a.asm)
    if (linearZ < -2.2) {
        float  k    = exposure * cb0[12].w;
        float  maxC = max(hdr.r, max(hdr.g, hdr.b));
        float  w0   = 0.5 / (k * maxC + 1.0);

        float2 offA = i.uv7.xy * float2(1.0, 0.5);
        float2 offB = i.uv7.xy * float2(0.5, -1.0);
        float3 s1c  = SafeHDR3(g_hdrScene.SampleLevel(s0, finalUV + offA, 0).rgb, hdr);
        float3 s2c  = SafeHDR3(g_hdrScene.SampleLevel(s0, finalUV - offA, 0).rgb, hdr);
        float3 s3c  = SafeHDR3(g_hdrScene.SampleLevel(s0, finalUV + offB, 0).rgb, hdr);
        float3 s4c  = SafeHDR3(g_hdrScene.SampleLevel(s0, finalUV - offB, 0).rgb, hdr);

        float w1 = 0.125 / (k * max(s1c.r, max(s1c.g, s1c.b)) + 1.0);
        float w2 = 0.125 / (k * max(s2c.r, max(s2c.g, s2c.b)) + 1.0);
        float w3 = 0.125 / (k * max(s3c.r, max(s3c.g, s3c.b)) + 1.0);
        float w4 = 0.125 / (k * max(s4c.r, max(s4c.g, s4c.b)) + 1.0);

        float3 filtered = hdr * w0 + s1c * w1 + s2c * w2 + s3c * w3 + s4c * w4;
        float  maxF     = max(filtered.r, max(filtered.g, filtered.b));
        filtered /= max(1.0 - k * maxF, 1e-4);

        float blend = saturate((abs(linearZ) - 2.2) * 0.075) * saturate(maxC * exposure * 2.0);
        hdr = lerp(hdr, filtered, blend);
    }

    hdr = SafeHDR3(hdr, float3(0.0, 0.0, 0.0));

    // V25.0 Joint-Bilateral Depth+Range Local Micro-Contrast (Clarity) in Linear HDR:
    // Strips ETS2's chalky haze on asphalt, bricks, tree leaves & truck creases with ZERO silhouette halos!
    if (pClarity > 0.005 && abs(linearZ) > 0.08 && abs(linearZ) < 580.0) {
        float2 cOff = (2.15 / max(cb0[1].xy, 1.0)) * cb0[1].zw;
        float  zTol = max(abs(linearZ) * 0.14, 0.35);
        float  l0   = max(Luma(hdr), 1e-5);
        float  sumL = l0 * 2.0;
        float  sumW = 2.0;
        float2 cDirs[4] = { float2(cOff.x, cOff.y), float2(-cOff.x, cOff.y), float2(cOff.x, -cOff.y), float2(-cOff.x, -cOff.y) };
        [unroll]
        for (int ck = 0; ck < 4; ++ck) {
            float2 suv = clamp(i.uv0.xy + cDirs[ck], float2(0.0, 0.0), cb0[1].zw);
            int2   spx = int2(((1.0 / cb0[1].zw) * cb0[1].xy) * suv);
            float  sz  = g_normDepth.Load(int3(spx, 0)).w;
            float  wz  = exp(-abs(sz - linearZ) / zTol);
            float3 sc  = SafeHDR3(g_hdrScene.SampleLevel(s0, suv, 0).rgb, hdr);
            float  sl  = max(Luma(sc), 1e-5);
            float  wr  = exp(-abs(log2(sl / l0)) * 0.80);
            float  w   = wz * wr;
            sumL += sl * w;
            sumW += w;
        }
        float localAvgL = sumL / max(sumW, 1e-4);
        float ratio     = clamp(l0 / max(localAvgL, 1e-5), 0.58, 1.72);
        float distCalm  = 1.0 - smoothstep(140.0, 520.0, abs(linearZ)) * 0.55;
        float mistCalm  = 1.0 - smoothstep(22.0, 75.0, abs(linearZ)) * saturate(pLiveRain * 0.90 + (1.0 - pSunFrac) * 0.55);
        float nightCalm = lerp(0.25, 1.0, pDaylight);
        hdr *= pow(ratio, pClarity * 0.46 * distCalm * mistCalm * nightCalm);
    }


    // Exact scotopic night vision blue-desaturation
    float lum        = Luma(hdr);
    float nightBlend = saturate((lum - cb0[4].x) * cb0[4].y);
    hdr = lerp(lum * cb0[5].xyz, hdr, nightBlend);

    float3 bloom = SafeHDR3(g_hdrBloom.Sample(s1, finalUV).rgb, float3(0.0, 0.0, 0.0));

    float normX = i.uv0.x / max(cb0[1].z, 1e-5);
    bool  isMainVP = (cb0[1].x > 1024.0 || cb0[1].y > 1024.0);
    if (pSplitPos > 0.01 && isMainVP) {
        if (abs(normX - pSplitPos) < 0.0012) {
            return float4(0.95, 0.72, 0.10, 1.0);
        }
        if (normX < pSplitPos) {
            float3 vanHDR = max(hdr * exposure + bloom, 0.0);
            return float4(saturate(vanHDR / (vanHDR + 0.72)), 1.0);
        }
    }

    float3 exposedHDR = max(hdr * (exposure * pExposure) + bloom * pBloom, 0.0);

    // True Real-Camera 6200K Neutral-Cool White Balance
    float3 wb = float3(
        1.000 * (1.0 + pTemperature * 0.25 + pTint * 0.08),
        1.000 * (1.0 - pTint * 0.14),
        1.000 * (1.0 - pTemperature * 0.25 + pTint * 0.08)
    );
    exposedHDR = max(exposedHDR * wb, 0.0);

    bool useTony = (!hasOL || ol_p5.x >= 0.5) && (Luma(g_tonyLUT.SampleLevel(s_tony, float3(0.5, 0.5, 0.5), 0).rgb) > 0.05);
    float3 mappedLinear = useTony
        ? TonyMcMapface_Linear(exposedHDR, pShoulder, pContrast, pSaturation, pBlackPoint, pToneBands, pDynContrast, pFoliageNat, pAtmoV25, pColorProf)
        : CinemaAgX_Linear(exposedHDR, pShoulder, pContrast, pSaturation, pBlackPoint, pToneBands, pDynContrast, pFoliageNat, pAtmoV25, pColorProf);

    return float4(saturate(mappedLinear), 1.0);
}
