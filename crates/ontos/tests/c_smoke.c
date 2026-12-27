/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Minimal C11 smoke test verifying clang-cl static linkage against conduit_ontos.lib. */
#include <stdio.h>
#include <stdlib.h>
#include "ontos.h"

static uint8_t* read_file_all(const char* path, size_t* out_len) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    *out_len = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    return buf;
}

int main(int argc, char** argv) {
    printf("ontos_version = %s\n", ontos_version());
    if (argc < 4) {
        fprintf(stderr, "usage: c_smoke <wimdo> <wismt> <arc>\n");
        return 2;
    }
    size_t wl = 0, sl = 0, al = 0;
    uint8_t* w = read_file_all(argv[1], &wl);
    uint8_t* s = read_file_all(argv[2], &sl);
    uint8_t* a = read_file_all(argv[3], &al);
    if (!w || !s || !a) {
        fprintf(stderr, "failed reading inputs\n");
        return 3;
    }

    OntosAsset* asset = ontos_load_xc2_memory(w, wl, s, sl, a, al, NULL, 0);
    free(w); free(s); free(a);
    if (!asset) {
        fprintf(stderr, "ontos_load_xc2_memory failed: %s\n", ontos_last_error());
        return 4;
    }

    OntosAssetInfo info = {0};
    if (ontos_get_info(asset, &info) != ONTOS_OK) {
        fprintf(stderr, "ontos_get_info failed: %s\n", ontos_last_error());
        ontos_free(asset);
        return 5;
    }
    int32_t head = ontos_find_bone(asset, "JU_head");
    printf("C-ABI OK: verts=%u idx=%u submeshes=%u mats=%u texs=%u bones=%u JU_head=%d\n",
           info.vertex_count, info.index_count, info.submesh_count,
           info.material_count, info.texture_count, info.bone_count, head);

    float* skins = (float*)calloc(info.bone_count * 16u, sizeof(float));
    float* models = (float*)calloc(info.bone_count * 16u, sizeof(float));
    OntosResult r = ontos_eval_pose(asset, -1, 0.0f, skins, models, info.bone_count);
    if (r != ONTOS_OK) {
        fprintf(stderr, "ontos_eval_pose failed: %s\n", ontos_last_error());
        free(skins); free(models); ontos_free(asset);
        return 6;
    }
    if (head >= 0) {
        const float* hm = models + (size_t)head * 16u;
        printf("C-ABI JU_head rest pos = (%.3f, %.3f, %.3f)\n", hm[12], hm[13], hm[14]);
    }
    free(skins);
    free(models);
    ontos_free(asset);
    return 0;
}
