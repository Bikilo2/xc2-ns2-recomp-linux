# Compiles the shaders of AMD FSR 3.1 (third_party/ffx_fsr3, FidelityFX SDK v1.1.4, GLSL) with glslc, validates them with spirv-val, and writes
# src/gfx/extras/fsr3_shaders.inc: every distinct program with the resources it binds, and a table from (pass, options) to the program. It
# stands in for the SDK's own shader compiler (FidelityFX_SC.exe), which exists for Windows only. The .inc is committed, so building the
# runtime needs neither the SDK nor a shader compiler.
# Run: python3 -I scripts/gen_fsr3_shaders.py   (exit 1 and no .inc written if a shader fails to compile or validate)
# glslc / spirv-val / spirv-opt: the GLSLC, SPIRV_VAL and SPIRV_OPT environment variables, else the ones on PATH.
#
# Options the runtime never asks for are not compiled, and src/gfx/extras/fsr3_sdk_linux.cpp refuses them: motion vectors at output size, motion
# vectors that carry the jitter, a depth that is not reversed (temporal_ffx.cpp make()), and 64-wide subgroups (the Vulkan backend never does).
import concurrent.futures, itertools, os, shutil, struct, subprocess, sys, tempfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sdk = os.path.join(root, "third_party", "ffx_fsr3")
gpu = os.path.join(sdk, "include", "FidelityFX", "gpu")
out_path = os.path.join(root, "src", "gfx", "extras", "fsr3_shaders.inc")

# FfxFsr3UpscalerPass -> the shader (ffx_fsr3upscaler_shaderblobs.cpp of the SDK)
PASSES = [
    ("PREPARE_INPUTS", "prepare_inputs"),
    ("LUMA_PYRAMID", "luma_pyramid"),
    ("SHADING_CHANGE_PYRAMID", "shading_change_pyramid"),
    ("SHADING_CHANGE", "shading_change"),
    ("PREPARE_REACTIVITY", "prepare_reactivity"),
    ("LUMA_INSTABILITY", "luma_instability"),
    ("ACCUMULATE", "accumulate"),
    ("ACCUMULATE_SHARPEN", "accumulate"),
    ("RCAS", "rcas"),
    ("DEBUG_VIEW", "debug_view"),
    ("GENERATE_REACTIVE", "autogen_reactive"),
]
# FSR3UPSCALER_SHADER_PERMUTATION_* bits (ffx_fsr3upscaler_private.h)
LANCZOS_LUT, HDR, LOW_RES_MV, JITTERED_MV, INVERTED, SHARPEN, WAVE64, FP16 = (1 << i for i in range(8))
# In the SDK's 16-bit variant (FFX_HALF=1) these two passes load, reduce and store nothing: the functions they hand to its downsampler are empty stubs
# (SpdLoadSourceImageH, SpdLoadH, SpdStoreH in their headers), so exposure and shading changes would never be measured. They stay 32-bit.
HALF_IS_STUB = {"luma_pyramid", "shading_change_pyramid"}
# the SDK's own arguments (gpu/fsr3upscaler/CMakeCompileFSR3UpscalerShaders.txt)
BASE = ["-DFFX_GPU=1", "-DFFX_GLSL=1", "-DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0",
        "-DFFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0", "-DFFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1",
        "-DFFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0", "-DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2"]


def tool(env, name):
    found = os.environ.get(env) or shutil.which(name)
    if not found:
        sys.stderr.write("%s not found (set %s)\n" % (name, env))
        sys.exit(1)
    return found


def run(cmd):
    r = subprocess.run(cmd, capture_output=True)
    if r.returncode != 0:
        raise RuntimeError("%s\n%s" % (" ".join(cmd), r.stderr.decode("utf-8", "replace")))
    return r.stdout


def options():
    """(pass index, pass name, shader, option bits) of every program the runtime can ask for."""
    for index, (name, shader) in enumerate(PASSES):
        for lut, hdr, fp16 in itertools.product((0, LANCZOS_LUT), (0, HDR), (0, FP16)):
            if fp16 and name == "RCAS":
                continue
            yield index, name, shader, lut | hdr | fp16 | LOW_RES_MV | INVERTED | (SHARPEN if name == "ACCUMULATE_SHARPEN" else 0)


def resources(words):
    """(kind, name, binding) of every resource the module declares: kind is cb, srv or uav. Samplers are the backend's own (binding 1000 up)."""
    names, binding, sets, storage_block, ops, variables = {}, {}, {}, set(), {}, []
    i = 5
    while i < len(words):
        op, n = words[i] & 0xFFFF, words[i] >> 16
        a = words[i + 1:i + n]
        if op == 5:                                      # OpName
            names[a[0]] = struct.pack("<%dI" % (len(a) - 1), *a[1:]).split(b"\0")[0].decode()
        elif op == 71 and a[1] == 33: binding[a[0]] = a[2]   # OpDecorate Binding / DescriptorSet / BufferBlock
        elif op == 71 and a[1] == 34: sets[a[0]] = a[2]
        elif op == 71 and a[1] == 3: storage_block.add(a[0])
        elif op in (25, 26, 28, 29, 30, 32): ops[a[0]] = (op, a[1:])   # OpTypeImage, Sampler, Array, RuntimeArray, Struct, Pointer
        elif op == 59: variables.append((a[1], a[0], a[2]))    # OpVariable: id, pointer type, storage class
        i += n
    out = []
    for var, ptr, storage in variables:
        if var not in binding:
            continue
        op, a = ops[ops[ptr][1][1]]
        if op == 26:
            continue
        if storage == 12 or op in (28, 29) or sets[var] != 0:   # storage buffer, array, other set: FSR 3 has none
            raise RuntimeError("unexpected resource %s" % names.get(var))
        kind = "cb" if op == 30 and storage == 2 else ("srv" if a[5] == 1 else "uav") if op == 25 else None
        if kind is None or not names.get(var):
            raise RuntimeError("unexpected resource %s" % names.get(var))
        out.append((kind, names[var], binding[var]))
    return sorted(out, key=lambda r: (("srv", "uav", "cb").index(r[0]), r[2]))


def compile_one(tools, tmp, job):
    glslc, spirv_val, spirv_opt = tools
    index, name, shader, bits = job
    src = os.path.join(sdk, "src", "backends", "vk", "shaders", "fsr3upscaler", "ffx_fsr3upscaler_%s_pass.glsl" % shader)
    spv = os.path.join(tmp, "%d_%d.spv" % (index, bits))
    defs = ["-DFFX_FSR3UPSCALER_OPTION_%s=%d" % (o, 1 if bits & b else 0) for o, b in (
        ("REPROJECT_USE_LANCZOS_TYPE", LANCZOS_LUT), ("HDR_COLOR_INPUT", HDR), ("LOW_RESOLUTION_MOTION_VECTORS", LOW_RES_MV),
        ("JITTERED_MOTION_VECTORS", JITTERED_MV), ("INVERTED_DEPTH", INVERTED), ("APPLY_SHARPENING", SHARPEN))]
    defs.append("-DFFX_HALF=%d" % (1 if bits & FP16 and shader not in HALF_IS_STUB else 0))
    # -g keeps the resource names through the optimiser; they are read here and then stripped
    run([glslc, "-fshader-stage=compute", "--target-env=vulkan1.2", "-Os", "-g", "-I" + gpu, "-I" + os.path.join(gpu, "fsr3upscaler")] + BASE + defs +
        ["-o", spv, src])
    data = open(spv, "rb").read()
    res = resources(struct.unpack("<%dI" % (len(data) // 4), data))
    run([spirv_opt, "--strip-debug", "--strip-nonsemantic", "--compact-ids", spv, "-o", spv])
    run([spirv_val, "--target-env", "vulkan1.2", spv])
    data = open(spv, "rb").read()
    return struct.unpack("<%dI" % (len(data) // 4), data), tuple(res)


def main():
    tools = tool("GLSLC", "glslc"), tool("SPIRV_VAL", "spirv-val"), tool("SPIRV_OPT", "spirv-opt")
    jobs = list(options())
    with tempfile.TemporaryDirectory() as tmp, concurrent.futures.ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 1)) as pool:
        try:
            results = list(pool.map(lambda j: compile_one(tools, tmp, j), jobs))
        except RuntimeError as e:
            sys.stderr.write(str(e) + "\n")
            return 1
    programs, table = {}, []
    for (index, name, shader, bits), key in zip(jobs, results):
        n = programs.setdefault(key, (len(programs), shader))[0]
        table.append("    {%d, 0x%02x, %d},   // %s%s%s%s" % (index, bits, n, name, " lut" if bits & LANCZOS_LUT else "", " hdr" if bits & HDR else "",
                                                              " fp16" if bits & FP16 else ""))
    out = ["// GENERATED by scripts/gen_fsr3_shaders.py: do not edit",
           "// SPIR-V of AMD FSR 3.1 (FidelityFX SDK v1.1.4, MIT, third_party/ffx_fsr3/LICENSE.txt), compiled with glslc -Os --target-env=vulkan1.2 and",
           "// checked with spirv-val. Used by fsr3_sdk_linux.cpp.", ""]
    rows = []
    for (words, res), (n, shader) in programs.items():
        out.append("static const uint32_t kFsr3Spv%d[] = {   // %s" % (n, shader))
        for i in range(0, len(words), 16):
            out.append("    " + " ".join("0x%08x," % w for w in words[i:i + 16]))
        out.append("};")
        out.append("static const Fsr3Resource kFsr3Res%d[] = {%s};" % (n, ", ".join('{"%s", %d}' % (r[1], r[2]) for r in res)))
        rows.append("    {kFsr3Spv%d, sizeof kFsr3Spv%d, kFsr3Res%d, %s}," % (n, n, n, ", ".join(str(sum(r[0] == k for r in res)) for k in ("srv", "uav", "cb"))))
    out += ["", "// resources in the order sampled images, storage images, uniform buffers", "static const Fsr3Program kFsr3Programs[] = {"] + rows + ["};", "",
            "// pass (FfxFsr3UpscalerPass), option bits (FSR3UPSCALER_SHADER_PERMUTATION_*), program", "static const Fsr3Choice kFsr3Choices[] = {"] + table + ["};", ""]
    with open(out_path, "w", newline="\n") as f:
        f.write("\n".join(out))
    print("%s: %d programs for %d choices, %d KiB of SPIR-V" % (out_path, len(programs), len(jobs), sum(len(k[0]) for k in programs) * 4 // 1024))
    return 0


if __name__ == "__main__":
    sys.exit(main())
