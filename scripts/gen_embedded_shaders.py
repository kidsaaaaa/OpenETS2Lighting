import os
import struct
import time

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
shader_dir = os.path.join(root, "shaders")
override_dir = os.path.join(root, "overrides_ets2_162")
out_path = os.path.join(root, "src", "embedded_shaders.h")
ov_out_path = os.path.join(root, "src", "embedded_overrides.h")

files = [
    ("kEmbedded_common_hlsl", "common.hlsl"),
    ("kEmbedded_pbr_ibl_precompute_hlsl", "pbr_ibl_precompute.hlsl"),
    ("kEmbedded_gtao_hlsl", "gtao.hlsl"),
    ("kEmbedded_lighting_ibl_hlsl", "lighting_ibl.hlsl"),
    ("kEmbedded_hdr_bloom_tonemap_hlsl", "hdr_bloom_tonemap.hlsl"),
    ("kEmbedded_aa_cas_hlsl", "aa_cas.hlsl"),
    ("kEmbedded_stage3_gi_ssr_hlsl", "stage3_gi_ssr.hlsl"),
    ("kEmbedded_ue5_atmosphere_hlsl", "ue5_atmosphere.hlsl"),
    ("kEmbedded_xegtao_vbgi_hlsl", "xegtao_vbgi.hlsl"),
]

build_filetime = int((time.time() + 11644473600.0) * 10000000.0)

with open(out_path, "w", encoding="utf-8", newline="\n") as out:
    out.write("#pragma once\n// Auto-generated from shaders/*.hlsl\n#include <cstdint>\n\nnamespace ol {\n\n")
    out.write(f"static constexpr uint64_t kEmbeddedBuildFileTime = {build_filetime}ULL;\n\n")
    for var_name, fname in files:
        fpath = os.path.join(shader_dir, fname)
        with open(fpath, "r", encoding="utf-8") as f:
            src = f.read()
        out.write(f'static const char {var_name}[] = R"HLSL_EMBED(\n')
        out.write(src)
        out.write('\n)HLSL_EMBED";\n\n')
    out.write("} // namespace ol\n")

print(f"Generated {out_path} ({os.path.getsize(out_path):,} bytes)")

# Embed all Stage-2 native ETS2 overrides so stale disk files in game dir NEVER hijack newer DLL builds!
ov_files = sorted(f for f in os.listdir(override_dir) if f.endswith(".hlsl")) if os.path.isdir(override_dir) else []
with open(ov_out_path, "w", encoding="utf-8", newline="\n") as out:
    out.write("#pragma once\n// Auto-generated from overrides_ets2_162/*.hlsl\n#include <cstddef>\n\nnamespace ol {\n\n")
    out.write("struct EmbeddedOverride {\n    const char* hash;\n    const char* hlsl;\n};\n\n")
    for idx, fname in enumerate(ov_files):
        fpath = os.path.join(override_dir, fname)
        with open(fpath, "r", encoding="utf-8") as f:
            src = f.read()
        out.write(f'static const char kEmbeddedOv_{idx}[] = R"HLSL_OV(\n')
        out.write(src)
        out.write('\n)HLSL_OV";\n\n')
    out.write("static const EmbeddedOverride kEmbeddedOverrides[] = {\n")
    for idx, fname in enumerate(ov_files):
        h = os.path.splitext(fname)[0]
        out.write(f'    {{ "{h}", kEmbeddedOv_{idx} }},\n')
    out.write("};\n")
    out.write(f"static constexpr size_t kEmbeddedOverrideCount = {len(ov_files)}u;\n")
    out.write("} // namespace ol\n")

print(f"Generated {ov_out_path} ({len(ov_files)} overrides, {os.path.getsize(ov_out_path):,} bytes)")

# Embed official MIT Tony McMapface 48x48x48 DXGI_FORMAT_R9G9B9E5_SHAREDEXP 3D LUT (h3r2tic/tony-mc-mapface)
dds_path = os.path.join(root, "third_party", "tony_mc_mapface", "tony_mc_mapface.dds")
lut_out  = os.path.join(root, "src", "embedded_tony_lut.h")
if os.path.exists(dds_path):
    raw = open(dds_path, "rb").read()
    assert len(raw) == 148 + 48 * 48 * 48 * 4, f"Unexpected Tony McMapface DDS size: {len(raw)}"
    words = struct.unpack_from(f"<{48 * 48 * 48}I", raw, 148)
    # Regenerate only when missing or older than DDS so clang++ builds stay fast!
    if (not os.path.exists(lut_out)) or (os.path.getmtime(lut_out) < os.path.getmtime(dds_path)):
        with open(lut_out, "w", encoding="utf-8", newline="\n") as out:
            out.write("#pragma once\n// Official MIT Tony McMapface 48x48x48 R9G9B9E5_SHAREDEXP 3D LUT (h3r2tic/tony-mc-mapface)\n")
            out.write("#include <cstdint>\n\nnamespace ol {\n")
            out.write("static constexpr uint32_t kTonyMcMapfaceDim = 48u;\n")
            out.write("static const uint32_t kTonyMcMapfaceLUT[48u * 48u * 48u] = {\n")
            for i in range(0, len(words), 16):
                chunk = ", ".join(f"0x{w:08X}u" for w in words[i:i+16])
                out.write(f"    {chunk},\n")
            out.write("};\n} // namespace ol\n")
        print(f"Generated {lut_out} ({os.path.getsize(lut_out):,} bytes)")
