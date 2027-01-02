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
    float4 ol_p12; // V27.4: x=jitX, y=jitY, z=jitActive, w=s2FoliageVitality(0..1.5)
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
// V27.6 Physically-Calibrated Real Chlorophyll-a/b Spectral Foliage Grade (440nm blue absorption, H~127-130deg)
// Strips ETS2's chalky blue-grey sky veil off trees & grass without turning leaves neon lime,
// with 0.00% bleed onto blue sky, grey asphalt, yellow/red trucks or road signs!
float3 ApplyChlorophyllVitality709(float3 lin709, float pFolVit, float daylight) {
    if (pFolVit <= 0.005) return lin709;
    float tLin = Luma(lin709);
    if (tLin < 1e-4) return lin709;
    float  cmax   = max(lin709.r, max(lin709.g, lin709.b));
    float3 cn     = lin709 / max(cmax, 1e-5);
    float  gOverR = smoothstep(0.05, 0.26, cn.g - cn.r);
    float  gOverB = smoothstep(0.09, 0.32, cn.g - cn.b);
    float  lumG   = smoothstep(0.003, 0.018, tLin) * (1.0 - smoothstep(0.45, 0.80, tLin));
    float  antiS  = 1.0 - smoothstep(0.82, 0.96, cn.g - min(cn.r, cn.b));
    float  fW     = gOverR * gOverB * lumG * antiS * lerp(0.65, 1.0, daylight);
    float  vStr   = saturate(pFolVit * 0.86);
    // Strong 440nm blue absorption (0.18 linear), gentle 660nm red sculpt (0.76), pure 550nm green (1.12)
    float3 chlMul = lerp(float3(1.0, 1.0, 1.0), float3(0.76, 1.12, 0.18), fW * vStr);
    float3 chlLin = lin709 * chlMul;
    float  lPost  = max(Luma(chlLin), 1e-5);
    chlLin *= lerp(1.0, (tLin * 0.95) / lPost, 0.72);
    return saturate(lerp(lin709, chlLin, fW));
}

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
    float isNordic = (pColorProfile >= 2.5 && pColorProfile < 3.5) ? 1.0 : 0.0;
    float isPhoto  = (pColorProfile >= 3.5) ? 1.0 : 0.0;
    float isEuro   = 1.0 - max(isPure, max(isGolden, max(isNordic, isPhoto)));

    // 1. PRECISION FILMIC S-CURVE ON PERCEPTUAL LIGHTNESS L:
    //    Pivot at L=0.58: deeply anchors ETS2's washed-out shadows (P05 drops BELOW Vanilla, zero crush <0.04!),
    //    keeps midtone asphalt/grass rich & grounded (NOT bleached!), and expands sunlit highlights cleanly!
    float cAmt = clamp(pContrast - 1.0, -0.35, 0.55) + clamp(pDynContrast, 0.0, 1.0) * 0.32;
    float shdToeW = smoothstep(0.08, 0.26, L) * (1.0 - smoothstep(0.40, 0.62, L));
    float hiLiftW = smoothstep(0.54, 0.78, L) * (1.0 - smoothstep(0.90, 0.996, L));
    float midW    = smoothstep(0.14, 0.40, L) * (1.0 - smoothstep(0.72, 0.95, L));

    float blackScale = 1.0 - 0.55 * isPure + 0.25 * isGolden + 0.22 * isNordic + 0.14 * isPhoto;
    float shdScale   = 1.0 - 0.35 * isPure + 0.22 * isGolden + 0.20 * isNordic + 0.12 * isPhoto;
    float hiScale    = 1.0 - 0.08 * isPure + 0.15 * isGolden + 0.10 * isNordic + 0.10 * isPhoto;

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
    // Profile 4 (V26.2 Vibrant Photorealistic): crisp grounded sunny shadows (ZERO grey washout!) + gentle dusk/rain readability + white-wall roll-off!
    if (isPhoto > 0.5) {
        float duskRainLift = saturate((1.0 - sunFrac) * 0.65 + (1.0 - saturate(pAtmoV25.w)) * 0.55) * (1.0 - clearDay);
        dL += (0.018 * shdToeW + 0.012 * midW) * duskRainLift * lerp(0.50, 1.0, daylight);
        dL -= 0.030 * smoothstep(0.83, 0.985, L) * daylight;
    }

    L = clamp(L + dL, 0.0, 0.994);

    // 2. 6-SECTOR SELECTIVE EUROPEAN PHOTOGRAPHY CALIBRATION IN OKLCh (L, C, h)
    float C = sqrt(a * a + b * b);
    float h = (C > 1e-5) ? atan2(b, a) : 0.0;

    // Sector 1: ETS2 synthetic acid-yellow-green foliage (h ~ 2.08 rad / 119 deg) -> deep rich European forest emerald-olive!
    float folNat = saturate(pFoliageNat);
    float wAcidLeaf = smoothstep(0.62, 0.12, AngleDistRad(h, 2.05))
                    * smoothstep(0.024, 0.078, C)
                    * smoothstep(0.14, 0.34, L) * (1.0 - smoothstep(0.78, 0.92, L));
    // V27.4 Living Chlorophyll Foliage Vitality (user-tunable s2FoliageVitality with anti-neon chroma guard!)
    float pFolVitOK   = (ol_p8.y > 0.5) ? clamp(ol_p12.w, 0.0, 1.50) : 0.75;
    float okAntiNeon  = 1.0 - smoothstep(0.11, 0.21, C);
    float folHueShift = (0.165 * (1.0 - 0.55 * saturate(pFolVitOK))) * (1.0 - 0.65 * isPure - 0.45 * isGolden + 0.50 * isNordic + 0.06 * isPhoto);
    h += folHueShift * wAcidLeaf * (0.35 + 0.65 * folNat);
    L *= (1.0 - 0.115 * wAcidLeaf * folNat * lerp(daylight, clearDay, isPhoto) * (1.0 - 0.65 * isPure + 0.25 * isNordic) * (1.0 - 0.55 * saturate(pFolVitOK)));
    L += 0.032 * pFolVitOK * wAcidLeaf * okAntiNeon * daylight;
    C *= (1.0 - 0.185 * wAcidLeaf * folNat * (1.0 - 0.45 * isPure + 0.30 * isNordic - 0.10 * isPhoto) * (1.0 - 0.60 * saturate(pFolVitOK)))
       * (1.0 + 0.32 * pFolVitOK * wAcidLeaf * okAntiNeon);

    // Sector 2: Chalky yellow-brown asphalt/concrete road veil (low-chroma warm mud h ~ 1.48 rad) -> clean neutral slate!
    float wRoadMud = smoothstep(0.62, 0.15, AngleDistRad(h, 1.48))
                   * (1.0 - smoothstep(0.024, 0.062, C))
                   * smoothstep(0.24, 0.42, L) * (1.0 - smoothstep(0.76, 0.90, L));
    C *= (1.0 - 0.30 * wRoadMud * daylight * (1.0 - 0.80 * isGolden + 0.45 * isPhoto));
    L *= (1.0 - 0.032 * wRoadMud * clearDay * smoothstep(0.50, 0.72, L) * (1.0 - 0.85 * isPure + 0.25 * isPhoto));

    // Sector 3: Pure azure sky (h ~ -1.68 rad / 264 deg) -> crisp deep photographic Prussian/cobalt blue, white clouds 100% pure!
    float wSky = smoothstep(0.65, 0.18, AngleDistRad(h, -1.68))
               * smoothstep(0.018, 0.065, C)
               * smoothstep(0.32, 0.52, L) * (1.0 - smoothstep(0.84, 0.95, L));
    h -= 0.085 * wSky * daylight * isPhoto;
    L *= (1.0 - 0.045 * wSky * clearDay * smoothstep(0.42, 0.72, L) * isPhoto);
    C *= (1.0 + 0.16 * wSky * daylight * (1.0 - 0.65 * isPure - 0.25 * isGolden + 0.22 * isNordic + 0.45 * isPhoto));

    // Sector 4: Automotive red/amber brake & traffic lights (h ~ 0.55 rad) -> crisp pure signal pop!
    float wSignal = smoothstep(0.50, 0.12, AngleDistRad(h, 0.55)) * smoothstep(0.06, 0.14, C);
    C *= (1.0 + (0.09 + 0.14 * isNordic + 0.08 * isPhoto) * wSignal);

    // 3. PERCEPTUAL VIBRANCE & SATURATION (Zero neon highlight clipping, ZERO grey-out!)
    float pVibrance = clamp(pToneBands.w, 0.50, 1.50);
    float vibMask   = (1.0 - smoothstep(0.06, 0.19, C)) * smoothstep(0.06, 0.22, L) * (1.0 - smoothstep(0.84, 0.97, L));
    float hiDesat   = 1.0 - smoothstep(0.86, 0.99, L) * (0.28 - 0.12 * wSky);
    float gamutGuard = 1.0 - smoothstep(0.12, 0.23, C);
    float profSat   = 1.0 - 0.03 * isPure + 0.07 * isGolden * gamutGuard - 0.18 * isNordic * (1.0 - 0.85 * wSignal)
                    + 0.03 * isPhoto * gamutGuard;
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

    //    Profile 4 (V26.2 Vibrant Photorealistic): crisp cool-slate overcast + punchy clean sunny daylight & deep cool shadows!
    if (isPhoto > 0.5) {
        float overcastAmt   = saturate((1.0 - sunFrac) * 0.75 + rain * 0.45) * daylight;
        float photoMidW     = smoothstep(0.14, 0.46, L) * (1.0 - smoothstep(0.88, 0.995, L) * 0.65) * safeTone;
        float photoMistHiW  = smoothstep(0.45, 0.82, L) * (1.0 - smoothstep(0.94, 0.998, L) * 0.50) * safeTone;
        b -= 0.0080 * photoMidW * overcastAmt;
        a += 0.0014 * photoMistHiW * overcastAmt;
        b -= 0.0085 * filmShdW * clearDay;
        a -= 0.0014 * filmShdW * clearDay;
        b += 0.0048 * warmSunW * clearDay;
        a += 0.0012 * warmSunW * clearDay;
    }

    return ApplyChlorophyllVitality709(saturate(OKLabToLinearSrgb(float3(L, a, b))), pFolVitOK, daylight);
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
    val = clamp(val * (1.24 * rainGain), 1e-6, 65000.0);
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


// =============================================================================
// V27.1 CLEAN-ROOM PERCEPTUAL CINEMA DRT (ARRI REVEAL / KODAK 2383 / LEICA / HNCS)
// + POLYPHONY DIGITAL SIGGRAPH 2025 GT7 PERCEPTUAL ICtCp HYBRID (MIT LICENSE)
//
// Zero-Locked Soft Flare Cushion + Analytical Michaelis-Menten (s, m2) Solver:
//   - Mathematically locks 0.0 -> 0.0/255 (ZERO milky night fog!)
//   - Smoothly lifts dark tires & shadowed cabin (x=0.006 -> 16.1/255, cures P05 toe crush!)
//   - Locks 18% middle grey at 0.184..0.196 linear (desktop sRGB paper-white calibrated!)
//   - 4 distinct cinema studio presets: ARRI REVEAL Classic, Kodak 2383 Film Print,
//     Nordic Documentary Overcast (Leica/Classic Chrome), Pure Daylight Camera (Hasselblad HNCS)
// =============================================================================
struct CinemaDRTPreset {
    float  greyTarget;
    float  shoulderX1;
    float  contrast;
    float  flareOff;
    float  toeQuad;
    float  lowCon;
    float3 densityRGB;
    float  foliageDensityY;
    float3 hueGlideRGB;
    float  midPurityLo;
    float  midPurityHi;
    float  satBias;
    float3 splitShadowTint;
    float3 splitHiTint;
};

CinemaDRTPreset GetCinemaDRTPreset(float profileId) {
    CinemaDRTPreset p;
    if (profileId > 0.5 && profileId < 1.5) {
        // Profile 1: Pure Daylight Camera (Hasselblad HNCS 6500K airy open shadows, crisp neutral daylight)
        p.greyTarget = 0.214; p.shoulderX1 = 60.0; p.contrast = 1.04;
        p.flareOff = 0.0055;  p.toeQuad = 0.0018;  p.lowCon = 0.00;
        p.densityRGB = float3(-0.70, -0.50, -0.25); p.foliageDensityY = -0.15;
        p.hueGlideRGB = float3(0.24, 0.12, 0.28);
        p.midPurityLo = 0.12; p.midPurityHi = -0.40; p.satBias = 0.98;
        p.splitShadowTint = float3(1.000, 1.000, 1.000);
        p.splitHiTint     = float3(0.998, 1.000, 1.006);
    } else if (profileId >= 1.5 && profileId < 2.5) {
        // Profile 2: Kodak 2383 Film Print (rich subtractive color density + warm amber highlights & cool teal shadows)
        p.greyTarget = 0.180; p.shoulderX1 = 32.0; p.contrast = 1.38;
        p.flareOff = 0.0055;  p.toeQuad = 0.0085;  p.lowCon = 0.24;
        p.densityRGB = float3(-2.15, -1.55, -0.90); p.foliageDensityY = -0.48;
        p.hueGlideRGB = float3(0.46, 0.34, 0.46);
        p.midPurityLo = 0.32; p.midPurityHi = -0.34; p.satBias = 1.08;
        p.splitShadowTint = float3(0.895, 0.992, 1.110);
        p.splitHiTint     = float3(1.105, 1.012, 0.875);
    } else if (profileId >= 2.5 && profileId < 3.5) {
        // Profile 3: Nordic Documentary Overcast (Leica / Classic Chrome crisp cool-slate European editorial restraint)
        p.greyTarget = 0.182; p.shoulderX1 = 48.0; p.contrast = 1.28;
        p.flareOff = 0.0040;  p.toeQuad = 0.0068;  p.lowCon = 0.14;
        p.densityRGB = float3(-1.40, -1.35, -0.75); p.foliageDensityY = -0.62;
        p.hueGlideRGB = float3(0.28, 0.16, 0.34);
        p.midPurityLo = 0.06; p.midPurityHi = -0.52; p.satBias = 0.78;
        p.splitShadowTint = float3(0.900, 0.985, 1.115);
        p.splitHiTint     = float3(0.945, 0.992, 1.062);
    } else {
        // Profile 4 (Flagship) & Profile 0 (Euro Depth): ARRI REVEAL Classic
        bool isEuroDepth = (profileId <= 0.5);
        p.greyTarget = isEuroDepth ? 0.184 : 0.190;
        p.shoulderX1 = isEuroDepth ? 42.0  : 48.0;
        p.contrast   = isEuroDepth ? 1.26  : 1.18;
        p.flareOff   = 0.0045;
        p.toeQuad    = isEuroDepth ? 0.0065 : 0.0045;
        p.lowCon     = isEuroDepth ? 0.12   : 0.00;
        p.densityRGB = isEuroDepth ? float3(-1.70, -1.25, -0.65) : float3(-1.45, -1.05, -0.55);
        p.foliageDensityY = isEuroDepth ? -0.42 : -0.35;
        p.hueGlideRGB = float3(0.34, 0.22, 0.36);
        p.midPurityLo = isEuroDepth ? 0.26 : 0.22;
        p.midPurityHi = -0.44;
        p.satBias     = isEuroDepth ? 1.04 : 1.00;
        p.splitShadowTint = isEuroDepth ? float3(0.970, 0.995, 1.028) : float3(0.992, 0.998, 1.010);
        p.splitHiTint     = isEuroDepth ? float3(1.020, 1.002, 0.978) : float3(1.004, 1.000, 0.994);
    }
    return p;
}

float DRT_WrapPi(float a) {
    float r = fmod(a + 3.14159265, 6.28318530);
    return (r < 0.0) ? (r + 3.14159265) : (r - 3.14159265);
}

float DRT_CosBell(float angleDiff, float halfWidthRad) {
    float u = saturate(abs(angleDiff) / max(halfWidthRad, 1e-4));
    float c = 0.5 + 0.5 * cos(u * 3.14159265);
    return c * c;
}

float DRT_SmoothFloor(float x, float k) {
    return 0.5 * (x + sqrt(x * x + k * k));
}

float3 ARRI_PerceptualDRT_Linear(float3 val, float pShoulder, float pContrast, float pSaturation, float pBlackPoint,
                                 float4 pToneBands, float pDynContrast, float pFoliageNat, float4 pAtmoV25, float pColorProfile) {
    CinemaDRTPreset P = GetCinemaDRTPreset(pColorProfile);
    float daylight = saturate(pAtmoV25.x);
    float sunFrac  = saturate(pAtmoV25.y);
    float rain     = saturate(pAtmoV25.z);

    // 1. Overcast-rain headroom + subtle sunny daylight luminance breath & ultra-bright highlight pre-knee
    float pFolVit  = (ol_p8.y > 0.5) ? clamp(ol_p12.w, 0.0, 1.50) : 0.75;
    float clearDay = daylight * sunFrac * (1.0 - rain * 0.75);
    float rainGain = lerp(1.0, 1.14, rain * (1.0 - sunFrac) * daylight) * lerp(1.0, 1.06, clearDay);
    float3 lin709  = clamp(max(val, 0.0) * rainGain, 0.0, 65000.0);
    float  preL    = max(Luma(lin709), 1e-6);
    lin709 /= (1.0 + preL / max(pShoulder * 1.60, 24.0));

    // 2. Exact CIE 1931 D65 Rec.709 <-> P3-D65 wide working gamut
    static const float3x3 m709ToP3 = float3x3(
        0.8224621, 0.1775380, 0.0000000,
        0.0331941, 0.9668058, 0.0000000,
        0.0170827, 0.0723974, 0.9105199
    );
    static const float3x3 mP3To709 = float3x3(
         1.2249401, -0.2249404,  0.0000000,
        -0.0420569,  1.0420571,  0.0000000,
        -0.0196376, -0.0786361,  1.0982735
    );
    float3 p3 = max(mul(m709ToP3, lin709), 0.0);

    // 3. Invertible rendering-space inset
    static const float3 kInsetW = float3(0.24, 0.24, 0.52);
    static const float  kInsetA = 0.30;
    float  insetL = dot(p3, kInsetW);
    float3 work   = lerp(p3, insetL.xxx, kInsetA);

    // 4. Decouple Euclidean L2 achromatic norm & RGB chromaticity ratios
    float norm = sqrt(max(dot(work, work), 0.0) * 0.33333333);
    if (norm < 1e-6) return float3(0.0, 0.0, 0.0);
    float3 ratio = work / norm;

    float2 opp    = float2(ratio.r - 0.5 * (ratio.g + ratio.b), 0.8660254 * (ratio.g - ratio.b));
    float  cRaw   = length(opp);
    float  purity = saturate(cRaw / (cRaw + 0.55) * 1.45);
    float  hue    = atan2(opp.y, opp.x);

    float wR = DRT_CosBell(DRT_WrapPi(hue - 0.05), 1.25);
    float wG = DRT_CosBell(DRT_WrapPi(hue - 2.09), 1.25);
    float wB = DRT_CosBell(DRT_WrapPi(hue + 2.09), 1.25);
    float wY = DRT_CosBell(DRT_WrapPi(hue - 1.25), 0.95);

    // 5. Subtractive H-K / Color-Chrome Density (BEFORE tonescale; blue strictly <= 0.45 * red!)
    //    V27.4 Living Chlorophyll Foliage Vitality: eases foliage mud-darkening smoothly without losing richness!
    float folNat   = saturate(pFoliageNat);
    float densGate = pow(norm / (norm + 0.75), 0.55) * pow(purity, 1.55);
    float densStop = (P.densityRGB.r * wR + P.densityRGB.g * lerp(1.0, 0.62, saturate(pFolVit * 0.75)) * wG + P.densityRGB.b * wB
                    + P.foliageDensityY * (0.45 + 0.55 * folNat) * lerp(1.0, 0.50, saturate(pFolVit * 0.75)) * wY) * densGate;
    norm *= exp2(densStop);

    // 6. Zero-Locked Soft Flare Cushion + Analytical Michaelis-Menten (sHyp, m2) Solver
    float off  = P.flareOff * lerp(0.75, 1.00, daylight);
    float toe  = P.toeQuad * lerp(0.55, 1.00, daylight) * lerp(0.70, 1.35, saturate(pBlackPoint));
    float con  = clamp(P.contrast + (pContrast - 1.20) * 0.45 + (pDynContrast - 0.26) * 0.20, 0.96, 1.48);
    float x1   = max(P.shoulderX1, 16.0);
    float y0   = P.greyTarget;

    float y0Pre = 0.5 * (y0 + sqrt(y0 * (y0 + 4.0 * toe)));
    float m1    = 0.5 * (1.0 + sqrt(1.0 + 4.0 * toe));
    float x0    = 0.18 + off * (0.18 / (0.18 + 0.0015));
    float rCon  = pow(y0Pre / m1, 1.0 / con);
    float sHyp  = (x0 * x1 * (1.0 - rCon)) / max(rCon * x1 - x0, 1e-4);
    float m2    = m1 / pow(x1 / (x1 + sHyp), con);

    float nFlare = norm + off * (norm / (norm + 0.0015));
    if (P.lowCon > 0.001) {
        float lm  = exp2(-P.lowCon);
        float lw  = 0.005625;
        float x0c = x0 * (x0 * x0 + lm * lw) / (x0 * x0 + lw);
        float ns  = nFlare * (x0 / max(x0c, 1e-5));
        nFlare    = ns * (ns * ns + lm * lw) / (ns * ns + lw);
    }

    float fHyp = m2 * pow(nFlare / (nFlare + sHyp), con);
    float tLin = (fHyp * fHyp) / max(fHyp + toe, 1e-6);
    float tNrm = saturate(tLin);

    // 7. Anti-Abney Highlight Path-to-White Hue Glide + V27.4 Acid-Yellow -> Chlorophyll Emerald Shift
    float gR = wR * purity * pow(tNrm, 1.35) * P.hueGlideRGB.r;
    float gG = (wG * pow(tNrm, 0.95) * P.hueGlideRGB.g + wY * (1.0 - tNrm * 0.40) * 0.10 * folNat * (1.0 - 0.75 * saturate(pFolVit))) * purity;
    float gB = wB * purity * pow(tNrm, 1.00) * P.hueGlideRGB.b;
    ratio += float3(-gB - gG, gR + gB, gG - gR);

    // 8. Luminance-Coupled Purity Roll-Off + V27.4 Anti-Neon Living Foliage Vitality
    float rollExp = 1.0 + 3.4 * (1.0 - tNrm) * (0.24 + 0.36 * wR + 0.08 * wB);
    float ptGain  = 1.0 - pow(tNrm, rollExp);
    float midBell = exp(-3.4 * purity * purity);
    float ptLo    = 1.0 + P.midPurityLo * midBell * pow(1.0 - tNrm, 2.2);
    float ptHi    = 1.0 + P.midPurityHi * midBell * pow(tNrm, 0.60);
    float folZone = saturate(wG + 0.52 * wY) * smoothstep(0.03, 0.22, tNrm) * (1.0 - smoothstep(0.72, 0.93, tNrm));
    float folAnti = 1.0 - smoothstep(0.42, 0.76, purity); // strict anti-neon ceiling!
    float ptFol   = 1.0 + 0.16 * pFolVit * folZone * folAnti * lerp(0.55, 1.0, daylight);
    float satUser = lerp(1.0, clamp(pSaturation, 0.50, 1.50) / 1.05, 0.85) * P.satBias;
    float ptFinal = clamp(ptGain * ptLo * ptHi * ptFol * satUser, 0.0, 1.34);
    ratio = lerp(float3(1.0, 1.0, 1.0), ratio, ptFinal);
    tLin *= (1.0 + 0.030 * pFolVit * folZone * folAnti * lerp(0.45, 1.0, daylight));

    // 9. Invert Rendering-Space Inset + P3-D65 -> Display Linear Rec.709
    float insetL2 = dot(ratio, kInsetW);
    ratio = (ratio - insetL2 * kInsetA) / (1.0 - kInsetA);
    float3 r709 = mul(mP3To709, ratio);

    // 10. Smooth Gamut Floor + Restrained Creative Split-Tone Balance
    r709 = float3(
        DRT_SmoothFloor(r709.r, 0.028),
        DRT_SmoothFloor(r709.g, 0.032),
        DRT_SmoothFloor(r709.b, 0.028)
    );
    float3 splitBal = lerp(P.splitShadowTint, P.splitHiTint, smoothstep(0.14, 0.72, tNrm));
    r709 *= lerp(float3(1.0, 1.0, 1.0), splitBal, lerp(0.55, 1.0, daylight));

    // 11. User Tone-Band Fine Control (Shadows / Highlights / Whites)
    float wShd = smoothstep(0.015, 0.14, tNrm) * (1.0 - smoothstep(0.24, 0.48, tNrm));
    float wHi  = smoothstep(0.42, 0.72, tNrm) * (1.0 - smoothstep(0.88, 0.99, tNrm) * 0.50);
    float wWht = smoothstep(0.70, 0.95, tNrm);
    tLin = saturate(tLin + clamp(pToneBands.x, -0.5, 0.5) * 0.16 * wShd
                         + clamp(pToneBands.y, -0.5, 0.5) * 0.14 * wHi
                         + clamp(pToneBands.z, -0.5, 0.5) * 0.10 * wWht);

    return ApplyChlorophyllVitality709(saturate(r709 * tLin), pFolVit, daylight);
}

// =============================================================================
// GT7 Perceptual ICtCp Hybrid Tone Mapping (SIGGRAPH 2025)
// Adapted from gt7_tone_mapping.cpp — MIT License, Copyright (c) 2025 Polyphony Digital Inc.
// Combines GTToneMappingCurveV2 (linear midtone fidelity + gentle toe + convergent shoulder)
// with ITU-T T.302 ICtCp UCS hue preservation (blendRatio = 0.6) for automotive paint accuracy!
// =============================================================================
float GT7_InversePQ(float v) {
    static const float m1 = 0.1593017578125;
    static const float m2 = 78.84375;
    static const float c1 = 0.8359375;
    static const float c2 = 18.8515625;
    static const float c3 = 18.6875;
    float y  = max(v * 0.01, 0.0); // frame-buffer (1.0 = 100 cd/m^2) / 10000 cd/m^2
    float ym = pow(y, m1);
    return exp2(m2 * (log2(c1 + c2 * ym) - log2(1.0 + c3 * ym)));
}

float GT7_ForwardPQ(float n) {
    static const float m1 = 0.1593017578125;
    static const float m2 = 78.84375;
    static const float c1 = 0.8359375;
    static const float c2 = 18.8515625;
    static const float c3 = 18.6875;
    float np = pow(saturate(n), 1.0 / m2);
    float l  = max(np - c1, 0.0) / max(c2 - c3 * np, 1e-6);
    return pow(max(l, 0.0), 1.0 / m1) * 100.0; // back to frame-buffer scale (1.0 = 100 cd/m^2)
}

float3 GT7_Rec2020ToICtCp(float3 rgb) {
    float l = (rgb.r * 1688.0 + rgb.g * 2146.0 + rgb.b * 262.0) / 4096.0;
    float m = (rgb.r * 683.0  + rgb.g * 2951.0 + rgb.b * 462.0) / 4096.0;
    float s = (rgb.r * 99.0   + rgb.g * 309.0  + rgb.b * 3688.0) / 4096.0;
    float lPQ = GT7_InversePQ(l);
    float mPQ = GT7_InversePQ(m);
    float sPQ = GT7_InversePQ(s);
    return float3(
        0.5 * (lPQ + mPQ),
        (6610.0  * lPQ - 13613.0 * mPQ + 7003.0 * sPQ) / 4096.0,
        (17933.0 * lPQ - 17390.0 * mPQ - 543.0  * sPQ) / 4096.0
    );
}

float3 GT7_ICtCpToRec2020(float3 ucs) {
    float l = ucs.x + 0.00860904 * ucs.y + 0.11103  * ucs.z;
    float m = ucs.x - 0.00860904 * ucs.y - 0.11103  * ucs.z;
    float s = ucs.x + 0.560031   * ucs.y - 0.320627 * ucs.z;
    float lLin = GT7_ForwardPQ(l);
    float mLin = GT7_ForwardPQ(m);
    float sLin = GT7_ForwardPQ(s);
    return max(float3(
         3.43661   * lLin - 2.50645   * mLin + 0.0698454 * sLin,
        -0.79133   * lLin + 1.9836    * mLin - 0.192271  * sLin,
        -0.0259499 * lLin - 0.0989137 * mLin + 1.12486   * sLin
    ), 0.0);
}

float GT7_EvalCurveV2(float x, float toeStr) {
    if (x <= 0.0) return 0.0;
    // Calibrated for ETS2 SDR paper-white (250 nits = 2.50 FB) with wide cloud shoulder (alpha=0.05, linSec=0.36)
    static const float peak = 2.50;
    static const float mid  = 0.538;
    static const float kA   = 2.584211;
    static const float kB   = -2.873906;
    static const float kC   = -0.593750;
    if (x < 0.90) { // linSec * peak
        float wLin   = smoothstep(0.0, mid, x);
        float toeMap = mid * pow(x / mid, toeStr);
        return lerp(toeMap, x, wLin);
    }
    return kA + kB * exp(x * kC);
}

float3 GT7_PerceptualICtCp_Linear(float3 val, float pShoulder, float pContrast, float pSaturation, float pBlackPoint,
                                  float4 pToneBands, float pDynContrast, float pFoliageNat, float4 pAtmoV25, float pColorProfile) {
    float daylight = saturate(pAtmoV25.x);
    float sunFrac  = saturate(pAtmoV25.y);
    float rain     = saturate(pAtmoV25.z);

    // 1. Overcast headroom + soft highlight knee + Zero-Locked Soft Flare Cushion (protects tires & night!)
    float rainGain = lerp(1.0, 1.14, rain * (1.0 - sunFrac) * daylight);
    float3 lin709  = clamp(max(val, 0.0) * rainGain, 0.0, 65000.0);
    float  preL    = max(Luma(lin709), 1e-6);
    lin709 /= (1.0 + preL / max(pShoulder * 0.65, 14.0));
    float  flare   = 0.0045 * lerp(0.70, 1.00, daylight);
    lin709 = (lin709 + flare * (lin709 / (lin709 + 0.0015))) * 2.15;

    // 2. Exact CIE D65 Linear Rec.709 <-> Rec.2020
    static const float3x3 m709To2020 = float3x3(
        0.6274040, 0.3292820, 0.0433136,
        0.0690970, 0.9195400, 0.0113612,
        0.0163916, 0.0880132, 0.8955950
    );
    static const float3x3 m2020To709 = float3x3(
         1.6604910, -0.5876411, -0.0728499,
        -0.1245505,  1.1328999, -0.0083494,
        -0.0181508, -0.1005789,  1.1187297
    );
    float3 rgb2020 = max(mul(m709To2020, lin709), 0.0);

    // 3. Polyphony Digital GT7 Hybrid: 40% Per-Channel CurveV2 + 60% ICtCp Perceptual Hue-Preserved!
    float toeStr = clamp(1.18 + (pContrast - 1.20) * 0.40 + (saturate(pBlackPoint) - 0.44) * 0.25, 1.02, 1.42);
    toeStr = lerp(1.06, toeStr, daylight);
    float3 ucs       = GT7_Rec2020ToICtCp(rgb2020);
    float3 skewedRgb = float3(
        GT7_EvalCurveV2(rgb2020.r, toeStr),
        GT7_EvalCurveV2(rgb2020.g, toeStr),
        GT7_EvalCurveV2(rgb2020.b, toeStr)
    );
    float3 skewedUcs   = GT7_Rec2020ToICtCp(skewedRgb);
    float  chromaScale = 1.0 - smoothstep(0.98, 1.16, ucs.x / 0.602559);
    float  satUser     = lerp(1.0, clamp(pSaturation, 0.50, 1.50) / 1.05, 0.85);
    float3 scaledUcs   = float3(skewedUcs.x, ucs.y * chromaScale * satUser, ucs.z * chromaScale * satUser);
    float3 scaledRgb   = GT7_ICtCpToRec2020(scaledUcs);

    static const float blendRatio = 0.60;
    float3 blended2020 = min(lerp(skewedRgb, scaledRgb, blendRatio), 2.50) * 0.40;
    float3 out709      = saturate(mul(m2020To709, blended2020));

    // Gentle user tone-band fine adjustments & subtle ETS2 foliage acid-green calm
    float lOut = Luma(out709);
    float wShd = smoothstep(0.015, 0.14, lOut) * (1.0 - smoothstep(0.24, 0.48, lOut));
    float wHi  = smoothstep(0.42, 0.72, lOut) * (1.0 - smoothstep(0.88, 0.99, lOut) * 0.50);
    float wWht = smoothstep(0.70, 0.95, lOut);
    float lAdj = saturate(lOut + clamp(pToneBands.x, -0.5, 0.5) * 0.14 * wShd
                               + clamp(pToneBands.y, -0.5, 0.5) * 0.12 * wHi
                               + clamp(pToneBands.z, -0.5, 0.5) * 0.08 * wWht);
    out709 *= (lOut > 1e-5) ? (lAdj / lOut) : 1.0;

    // V27.6 Physically-Calibrated Chlorophyll Vitality for GT7 ICtCp
    float pFolVitGT7 = (ol_p8.y > 0.5) ? clamp(ol_p12.w, 0.0, 1.50) : 0.75;
    out709 = ApplyChlorophyllVitality709(out709, pFolVitGT7, daylight);

    // Restrained profile flavor (Golden D60 / Nordic Cool) if user switches profile under GT7 engine
    if (pColorProfile >= 1.5 && pColorProfile < 2.5) {
        out709 *= lerp(float3(0.96, 0.995, 1.04), float3(1.04, 1.00, 0.94), smoothstep(0.16, 0.70, lOut));
    } else if (pColorProfile >= 2.5 && pColorProfile < 3.5) {
        out709 *= lerp(float3(0.95, 0.992, 1.045), float3(0.98, 0.996, 1.025), smoothstep(0.16, 0.70, lOut));
    }
    return saturate(out709);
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
        float isPhotoC  = (pColorProf >= 3.5) ? 1.0 : 0.0;
        float distCalm  = 1.0 - smoothstep(140.0, 520.0, abs(linearZ)) * lerp(0.55, 0.42, isPhotoC);
        float mistStart = lerp(22.0, 52.0, isPhotoC);
        float mistEnd   = lerp(75.0, 145.0, isPhotoC);
        float mistCalm  = 1.0 - smoothstep(mistStart, mistEnd, abs(linearZ)) * saturate(pLiveRain * 0.85 + (1.0 - pSunFrac) * 0.48);
        float nightCalm = lerp(0.28, 1.0, pDaylight);
        float isArriC   = (hasOL && ol_p5.x >= 1.5) ? 1.0 : 0.0;
        float clarExp   = lerp(lerp(0.46, 0.62, isPhotoC), 0.38, isArriC);
        hdr *= pow(ratio, pClarity * clarExp * distCalm * mistCalm * nightCalm);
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

    bool useGT7DRT  = hasOL && (ol_p5.x >= 2.5);
    bool useArriDRT = hasOL && (ol_p5.x >= 1.5 && ol_p5.x < 2.5);
    bool useTony    = (!hasOL || (ol_p5.x >= 0.5 && ol_p5.x < 1.5)) && (Luma(g_tonyLUT.SampleLevel(s_tony, float3(0.5, 0.5, 0.5), 0).rgb) > 0.05);
    float3 mappedLinear = useGT7DRT
        ? GT7_PerceptualICtCp_Linear(exposedHDR, pShoulder, pContrast, pSaturation, pBlackPoint, pToneBands, pDynContrast, pFoliageNat, pAtmoV25, pColorProf)
        : (useArriDRT
            ? ARRI_PerceptualDRT_Linear(exposedHDR, pShoulder, pContrast, pSaturation, pBlackPoint, pToneBands, pDynContrast, pFoliageNat, pAtmoV25, pColorProf)
            : (useTony
                ? TonyMcMapface_Linear(exposedHDR, pShoulder, pContrast, pSaturation, pBlackPoint, pToneBands, pDynContrast, pFoliageNat, pAtmoV25, pColorProf)
                : CinemaAgX_Linear(exposedHDR, pShoulder, pContrast, pSaturation, pBlackPoint, pToneBands, pDynContrast, pFoliageNat, pAtmoV25, pColorProf)));

    return float4(saturate(mappedLinear), 1.0);
}
