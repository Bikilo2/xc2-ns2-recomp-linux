#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Build the §1122 Phase 1 offline Semantic Material ID lookup table (`semantic_mat.bin`)
from `work/scene_scan/hash_dict.json` (23,975 texture hashes across 47 XC2 maps).

Binary format (`semantic_mat.bin`, little-endian, ~280 KB):
  Header (16 bytes):
    char     magic[4] = "XCSM"
    uint32_t version  = 1
    uint32_t count    = N (entries sorted ascending by hash)
    uint32_t reserved = 0
  Entries (N * 12 bytes, sorted by hash for O(log N) bsearch or startup unordered_map load):
    uint64_t hash     (64-bit FNV-1a content hash matching nvn_replay_workbench.cpp)
    uint8_t  sem_id   (0..16 Semantic Material ID)
    uint8_t  conf     (0..255 confidence score)
    uint16_t flags    (bit0=is_char_model, bit1=is_normal_or_packed, bit2=is_foliage_src, bit3=is_emissive_hint)
"""
from __future__ import annotations

import argparse
import collections
import json
import pathlib
import re
import struct
import sys

SEM_UNKNOWN = 0
SEM_STONE_ROCK = 1
SEM_WOOD_BARK = 2
SEM_METAL_ARMOR = 3
SEM_SOIL_SAND = 4
SEM_SNOW_ICE = 5
SEM_GRASS_FOLIAGE = 6
SEM_GLOWING_FLORA = 7
SEM_WATER_LIQUID = 8
SEM_CHAR_SKIN = 9
SEM_CHAR_HAIR = 10
SEM_CLOTH_LEATHER = 11
SEM_CHAR_EYE = 12
SEM_CRYSTAL_GLASS = 13
SEM_CLOUD_SKY_VFX = 14
SEM_ARCHITECTURE = 15
SEM_EMISSIVE_LAMP = 16
SEM_TITAN_BODY = 17

SEM_NAMES = {
    SEM_UNKNOWN: "Unknown",
    SEM_STONE_ROCK: "StoneRock",
    SEM_WOOD_BARK: "WoodBark",
    SEM_METAL_ARMOR: "MetalArmor",
    SEM_SOIL_SAND: "SoilSand",
    SEM_SNOW_ICE: "SnowIce",
    SEM_GRASS_FOLIAGE: "GrassFoliage",
    SEM_GLOWING_FLORA: "GlowingFlora",
    SEM_WATER_LIQUID: "WaterLiquid",
    SEM_CHAR_SKIN: "CharSkin",
    SEM_CHAR_HAIR: "CharHair",
    SEM_CLOTH_LEATHER: "ClothLeather",
    SEM_CHAR_EYE: "CharEye",
    SEM_CRYSTAL_GLASS: "CrystalGlass",
    SEM_CLOUD_SKY_VFX: "CloudSkyVfx",
    SEM_ARCHITECTURE: "Architecture",
    SEM_EMISSIVE_LAMP: "EmissiveLamp",
    SEM_TITAN_BODY: "TitanBody",
}

FLAG_CHAR_MODEL = 1 << 0
FLAG_NON_ALBEDO_MAP = 1 << 1
FLAG_FOLIAGE_SRC = 1 << 2
FLAG_EMISSIVE_HINT = 1 << 3

# Ordered, auditable substring/token rules: (semantic_id, confidence, regex_pattern)
# Character-specific rules are gated on is_char_asset or explicit char tokens to prevent false positives on world assets.
CHAR_RULES = [
    (SEM_CHAR_EYE, 245, re.compile(r"(?:^|[_\-/\s])(EYE|EYES|EYEB|EYEBLM|HITOMI|IRIS|SCLERA|MATUGE|EYELASH|BROW|MAYU)(?:[_\-/\s0-9]|$)")),
    (SEM_CHAR_HAIR, 240, re.compile(r"(?:^|[_\-/\s])(HAIR|HAIRB|KAMI|PONYTAIL|BRAID|BANGS|FUR_HEAD)(?:[_\-/\s0-9]|$)")),
    (SEM_CRYSTAL_GLASS, 238, re.compile(r"(?:^|[_\-/\s])(CORE|CRYSTAL|CRYS|CRISTAL|CRISTALR|GEM|JEWEL|AETHER_CORE|AEGIS_CORE)(?:[_\-/\s0-9]|$)")),
    (SEM_EMISSIVE_LAMP, 236, re.compile(r"(?:^|[_\-/\s])(GLO|GLOB|GLOC|GLOLINE|EMIS|EMISSIVE)(?:[_\-/\s0-9]|$)")),
    (SEM_CHAR_SKIN, 235, re.compile(r"(?:^|[_\-/\s])(FACE|FACEB|SKIN|HADA|HEAD|HAND|ARM|LEG|FEET|FOOT|CHEEK|LIP|MOUTH|EAR|NOSE|NECK|DEKO_AZA)(?:[_\-/\s0-9]|$)")),
    (SEM_METAL_ARMOR, 225, re.compile(r"(?:^|[_\-/\s])(METAL|MTL|META|ARMOR|ARMOUR|IRON|STEEL|GOLD|SILVER|BRASS|CHROME|BLADE|SWORD|WEAPON|WP\d|SHIELD|BUCKLE|CHAIN|RING|HELM|GEAR|MECH|ROBOT|POPPI|HANA|HAIRACCE)(?:[_\-/\s0-9]|$)")),
    (SEM_CLOTH_LEATHER, 220, re.compile(r"(?:^|[_\-/\s])(CLOTH|CLOT|FABRIC|DRESS|COAT|CAPE|CLOAK|SHIRT|TSHIRT|PANTS|SKIRT|SUIT|JACKET|BOOT|SHOE|GLOVE|LEATHER|BELT|RIBBON|SCARF|HAT|HOOD|FUR|TAIL|WING|BAG|POUCH|VEST|SLEEVE|SOCK|TIGHT|ACC|ORNAMENT|PONCHO|BODY)(?:[_\-/\s0-9]|$)")),
]

WORLD_RULES = [
    # High-priority specific classes first (supports both delimited and XC2 compound names like GROUNDROCKA, SFFLOOR, BASEWALL)
    (SEM_CLOUD_SKY_VFX, 240, re.compile(r"(?:CLOUD|SKY|AURORA|RAINBOW|VFX|PARTICLE|SMOKE|FLARE|LENS|HALO|(?:^|[_\-/\s])(SUN|MOON|STAR|FOG|MIST|HAZE|DUST|SPARK|EF\d|EFF_)(?:[_\-/\s0-9]|$))")),
    (SEM_WATER_LIQUID, 240, re.compile(r"(?:WATER|WATERFALL|PUDDLE|OCEAN|SPLASH|RIPPLE|LIQUID|POISON|MAGMA|AQUA|(?:^|[_\-/\s])(WAT\d*|LAKE|RIVER|FALL|POND|SEA|STREAM|SPRING|WAVE|FOAM|LAVA|OIL|MIZU|TAKI)(?:[_\-/\s0-9]|$))")),
    (SEM_GLOWING_FLORA, 235, re.compile(r"(?:GLOW|BIOLUM|SPORE|SHROOM|MUSH|KINOKO|CORAL|SANGO|PHOS|FLUO|AURA_PLNT|LIGHT_FLOWER|FLOWER_GLOW|HIKARI|EMIS_PLNT)")),
    (SEM_EMISSIVE_LAMP, 235, re.compile(r"(?:LANTERN|TORCH|TAIMATSU|CANDLE|BRAZIER|BONFIRE|EMBER|EMISSIVE|CHANDELIER|ETHER_TANK|ETHER_PIPE|BEACON|BILLBOARD|LAMPL?|LIGHTA|(?:^|[_\-/\s])(LA\d{4}|LGT|FIRE|FLAME|EMIS|NEON|SIGN|MONITOR|SCREEN|HOLO)(?:[_\-/\s0-9]|$))")),
    (SEM_CRYSTAL_GLASS, 230, re.compile(r"(?:CRYSTAL|CRYS|CRISTAL|GLASS|MIRROR|PRISM|QUARTZ|AMBER|DIAMOND|STAINED|VITRA|(?:^|[_\-/\s])(GEM|JEWEL|CORE|TRANSP|LENS)(?:[_\-/\s0-9]|$))")),
    (SEM_SNOW_ICE, 235, re.compile(r"(?:SNOW|ICICLE|FROST|GLACIER|TUNDRA|BLIZZARD|SLEET|SLUSH|FROZEN|FREEZE|(?:^|[_\-/\s])(ICE|YUKI|KORI|KOORI)(?:[_\-/\s0-9]|$))")),
    # Stone / Architecture / Metal checked BEFORE Wood so Tantal stone slabs & iron props never fall into Wood
    (SEM_STONE_ROCK, 230, re.compile(r"(?:ROCK|CLIFF|CAVE|CRAG|BOULDER|PEBBLE|SLATE|GRANITE|MARBLE|LIMESTONE|BASALT|STRATA|MINERAL|DOUKUTSU|CANYON|MOUNTAIN|(?:^|[_\-/\s])(ROK\d*|RK\d{4}[A-Z]?|STONE|STN|CLF\d*|ORE|IWA|ISHI|GAKE|MTN)(?:[_\-/\s0-9]|$))")),
    (SEM_METAL_ARMOR, 228, re.compile(r"(?:METAL|IRON|STEEL|BRASS|BRONZE|COPPER|CHROME|TITANIUM|AIRSHIP|INDUSTRIAL|CONTAINER|CUTLERY|ANVIL|CANNON|TURRET|ARMOR|WEAPON|ANCHOR|BOMBE|(?:^|[_\-/\s])(MTL\d*|IRO|TETSU|GOLD|SILVER|ALUM|RUST|PIPE|DUCT|VALVE|GEAR|COG|CHAIN|FENCE|GRATE|RAIL|CABLE|WIRE|BOLT|RIVET|PLATE|SHIP|HULL|TANK|ENGINE|MACHINE|MECH|CRANE|FACTORY|FORGE|POTL?)(?:[_\-/\s0-9]|$))")),
    (SEM_ARCHITECTURE, 222, re.compile(r"(?:WALL|WALRUI|KABE|FLOOR|YUKA|PAVING|BRICK|RENGA|PILLAR|COLUMN|HASHIRA|STAIR|KAIDAN|ROOF|YANE|TOWER|CASTLE|TEMPLE|RUIN|SHRINE|MONUMENT|STATUE|COBBLESTONE|PLAZA|FOUNDATION|CONCRETE|PLASTER|STUCCO|MASONRY|BUILDING|HOUSE|PALACE|CATHEDRAL|ALTAR|WINDOW|MADO|SHUTTER|BALCONY|RAILING|BRIDGE|(?:^|[_\-/\s])(PAVE|TILE|SLAB|ARCH|STEP|RUI\d*|GATE|MON|TOMB|CRYPT|FORT|BU\d{4}[A-Z]?|IN\d{4}[A-Z]?|DR\d{4}[A-Z]?|TN\d{2})(?:[_\-/\s0-9]|$))")),
    (SEM_WOOD_BARK, 225, re.compile(r"(?:WOOD|BARK|TRUNK|PLANK|TIMBER|LUMBER|BRANCH|STUMP|TWIG|BAMBOO|MARUTA|CRATE|BARREL|WAGON|BENCH|SHELF|CABINET|SCAFFOLD|LADDER|SIGNPOST|BASKET|(?:^|[_\-/\s])(WOO|TREE|LOG|BOARD|DECK|BEAM|ROOT|KI\d*|MOKU|ITA|CART|TABLE|CHAIR|PIER|DOCK|BOAT|MAST)(?:[_\-/\s0-9]|$))")),
    (SEM_GRASS_FOLIAGE, 225, re.compile(r"(?:GRASS|LAWN|LEAF|LEAVES|FOLIAGE|FLORA|PLANT|FLOWER|PETAL|SHRUB|FERN|MOSS|KOKE|VINE|TSUTA|WEED|CLOVER|WHEAT|MEADOW|TURF|FOREST|CANOPY|NEEDLE|KELP|SEAWEED|ALGAE|(?:^|[_\-/\s])(PLNT\d*|HANA|BUSH|IVY|REED|CROP|FIELD|GRDGR\d*|GRDVI\d*|KUSA|PINE|PALM|MPF)(?:[_\-/\s0-9]|$))")),
    (SEM_SOIL_SAND, 220, re.compile(r"(?:SOIL|DIRT|SAND|SUNA|TSUCHI|DORO|EARTH|GRAVEL|GROUND|BEACH|DUNE|DESERT|VOLCANIC|TERRAIN|(?:^|[_\-/\s])(MUD|CLAY|GRIT|GRD\d*|GRDSO\d*|PATH|TRAIL|ROAD|ASH|PEAT|LOAM|LAND|BASE\d{4}\w*)(?:[_\-/\s0-9]|$))")),
    (SEM_CLOTH_LEATHER, 215, re.compile(r"(?:CLOTH|CLOT|FABRIC|BANNER|AWNING|CURTAIN|CARPET|TAPESTRY|HAMMOCK|CUSHION|PILLOW|BLANKET|LEATHER|PATTERN|(?:^|[_\-/\s])(FLAG|TENT|SAIL|RUG|ROPE|NET|SACK|BAG|BED|FUR|HIDE|STALL)(?:[_\-/\s0-9]|$))")),
    (SEM_TITAN_BODY, 215, re.compile(r"(?:SHINNZYUU|SHINJUU|OUTBODY|TITAN|KYOSHIN|SKIN_TITAN|HIDE_TITAN|SCALE_TITAN|SHELL_TITAN|FIN_TITAN|SKULL|ORGAN|VEIN|TENDON|FLESH|GILL|(?:^|[_\-/\s])(BODY\d*|BONE|RIB)(?:[_\-/\s0-9]|$))")),
    # Secondary architecture/prop fallbacks (doors, props, generic OB/OJ/OT/GR assets)
    (SEM_ARCHITECTURE, 185, re.compile(r"(?:(?:^|[_\-/\s])(DOOR|COUNTER|POSTER|PAINTING|FRAME|BOOK|VASE|JAR|BOTTLE|CUP|DISH|BOX|CHEST|OB\d{4}[A-Z]?|OJ\d{2}[A-Z]?|OT\d{4}[A-Z]?|GR\d{4}[A-Z]?)(?:[_\-/\s0-9]|$))")),
]

NON_ALBEDO_RE = re.compile(r"(?:^|[_\-])(NRM|NRMB|NORM|NORMAL|SMPAC|SPEC|SPC|SPM|SPMB|ROUGH|MET|MTL|META|AO|MASK|MASKA|MSK|MSKB|PRM|BLM|GLO|GLOB|GLOC|GLOLINE|CUBE|LUT|NOISE|GRAD|RAMP|SHADOW|DEPTH|P[1-9]|P10)(?:[_\-0-9]|$)")
EMISSIVE_HINT_RE = re.compile(r"(?:GLOW|EMIS|LAMP|LIGHT|LGT|FIRE|FLAME|TORCH|NEON|CORE|CRYSTAL|LUM|BIOLUM|SPORE|SHROOM|HIKARI|ETHER)")


def classify_entry(entry: dict) -> tuple[int, int, int]:
    name = (entry.get("name") or "").upper()
    src = (entry.get("source") or "").lower()
    xbc = (entry.get("xbc1_path") or "").lower()
    mats = [str(m).upper() for m in (entry.get("materials") or [])]
    models = [str(m).lower() for m in (entry.get("models") or [])]
    maps = [str(m).lower() for m in (entry.get("maps") or [])]

    flags = 0
    is_char = (
        any(p in src or p in xbc for p in ("/model/pc/", "/model/bl/", "/model/np/", "/model/en/", "/model/wp/", "\\pc\\", "\\bl\\", "\\np\\"))
        or any(m.startswith(("/model/pc", "/model/bl", "/model/np", "/model/en", "/model/wp", "pc", "bl", "np", "en", "wp")) for m in models)
        or bool(re.match(r"^(PC|BL|NP|EN|WP|FL)\d{4}", name))
    )
    if is_char:
        flags |= FLAG_CHAR_MODEL
    if NON_ALBEDO_RE.search(name):
        flags |= FLAG_NON_ALBEDO_MAP
    if ":foliage[" in src:
        flags |= FLAG_FOLIAGE_SRC

    # Build combined search corpus: prioritize explicit material names + texture name
    mat_text = " ".join(mats)
    combined = f"{name} {mat_text}"
    if EMISSIVE_HINT_RE.search(combined):
        flags |= FLAG_EMISSIVE_HINT

    # 1. Explicit foliage archive source
    if ":foliage[" in src:
        if any(m in ("ma07a", "ma07b") for m in maps) and (flags & FLAG_EMISSIVE_HINT or "FLOWER" in combined or "BLUE" in combined or "MUSH" in combined):
            return SEM_GLOWING_FLORA, 230, flags
        return SEM_GRASS_FOLIAGE, 235, flags

    # 2. Env archive source
    if ":env[" in src:
        return SEM_CLOUD_SKY_VFX, 240, flags

    # 3. Character / Blade / NPC / Enemy / Weapon models
    if is_char:
        for sem_id, conf, pat in CHAR_RULES:
            if pat.search(combined):
                return sem_id, conf, flags
        # Weapon models default to MetalArmor
        if "/model/wp/" in src or name.startswith("WP"):
            return SEM_METAL_ARMOR, 180, flags
        # Generic char/blade model texture fallback -> ClothLeather (low conf, safer than guessing Skin)
        return SEM_CLOTH_LEATHER, 120, flags

    # 4. World / Map / Prop textures — match texture name FIRST (strongest signal), then material list
    is_uraya = ("ma07a" in src or "ma07b" in src or "ma07a" in maps or "ma07b" in maps or name.startswith(("MA07A", "MA07B")))
    if is_uraya and (flags & FLAG_EMISSIVE_HINT):
        if re.search(r"(?:PLNT|PLANT|FLOWER|GRASS|LEAF|MOSS|MUSH|SHROOM|SPORE|CORAL|TREE|VINE|FLORA|WEED|BIOLUM|GLOW)", combined):
            return SEM_GLOWING_FLORA, 240, flags

    # Pass 4a: Primary texture name match (prevents shared metal/stone textures from being overridden by a secondary prop material)
    for sem_id, conf, pat in WORLD_RULES:
        if pat.search(name):
            return sem_id, conf, flags

    # Pass 4b: Material list match
    for sem_id, conf, pat in WORLD_RULES:
        if pat.search(mat_text):
            return sem_id, max(conf - 10, 150), flags

    # 5. Low-confidence structural fallbacks from archive/map context
    if "ma15a" in src or "ma16a" in src or name.startswith(("MA15A", "MA16A")):
        # Tantal exterior/interior default is Architecture/Stone (never Wood!)
        return SEM_STONE_ROCK, 110, flags
    if "ma11a" in src or name.startswith("MA11A"):
        # Mor Ardain industrial titan -> Stone/Metal
        return SEM_STONE_ROCK, 105, flags
    if "BODY" in combined:
        return SEM_TITAN_BODY, 175, flags
    if ":hi[" in src or ":low[" in src:
        # Unlabelled map tile texture: keep Unknown (conf 0) so downstream falls back cleanly to G-Buffer mat_class
        return SEM_UNKNOWN, 0, flags

    return SEM_UNKNOWN, 0, flags


def main() -> int:
    repo_root = pathlib.Path(__file__).resolve().parents[2]
    scan_dir = repo_root / "work" / "scene_scan"
    ap = argparse.ArgumentParser()
    ap.add_argument("--hash-dict", default=str(scan_dir / "hash_dict.json"))
    ap.add_argument("--out-bin", default=str(scan_dir / "semantic_mat.bin"))
    ap.add_argument("--out-report", default=str(scan_dir / "semantic_mat_report.json"))
    ap.add_argument("--scene-scans", nargs="*", default=[
        str(scan_dir / "ma05a_merged.json"),
        str(scan_dir / "ma07a_merged.json"),
    ])
    args = ap.parse_args()

    hd_path = pathlib.Path(args.hash_dict)
    if not hd_path.is_file():
        sys.stderr.write(f"hash_dict not found: {hd_path}\n")
        return 1

    data = json.loads(hd_path.read_text(encoding="utf-8"))
    hashes: dict = data.get("hashes", {})

    rows: list[tuple[int, int, int, int]] = []
    cat_counts = collections.Counter()
    high_conf_counts = collections.Counter()
    unclassified_tokens = collections.Counter()
    map_cov = collections.defaultdict(lambda: [0, 0])  # [classified, total]
    samples = {
        "tantal_stone_or_wood": [],
        "uraya_glowing_flora": [],
        "char_eye_hair_skin": [],
    }
    hash_to_sem: dict[str, tuple[int, int]] = {}

    for h_hex, entry in hashes.items():
        try:
            h_u64 = int(h_hex, 16)
        except ValueError:
            continue
        sem_id, conf, flags = classify_entry(entry)
        rows.append((h_u64, sem_id, conf, flags))
        hash_to_sem[h_hex.lower()] = (sem_id, conf)
        cat_counts[SEM_NAMES[sem_id]] += 1
        if conf >= 180:
            high_conf_counts[SEM_NAMES[sem_id]] += 1

        # Per-map coverage
        m_list = entry.get("maps") or []
        if not m_list:
            src = entry.get("source") or ""
            m_match = re.match(r"^(ma\d+[a-z])", src.lower())
            if m_match:
                m_list = [m_match.group(1)]
        for mp in m_list:
            map_cov[mp][1] += 1
            if sem_id != SEM_UNKNOWN:
                map_cov[mp][0] += 1

        nm = entry.get("name") or ""
        mats = entry.get("materials") or []
        if sem_id == SEM_UNKNOWN:
            for tok in re.split(r"[^A-Za-z0-9]+", (nm + " " + " ".join(mats)).upper()):
                if len(tok) >= 3 and not tok.startswith("MA") and not tok.isdigit() and tok not in ("LOW", "COL", "NRM", "TEMP0000", "TEMP0001"):
                    unclassified_tokens[tok] += 1

        # Validation samples
        if any(mp in ("ma15a", "ma16a") for mp in m_list) and len(samples["tantal_stone_or_wood"]) < 25:
            if sem_id in (SEM_WOOD_BARK, SEM_STONE_ROCK, SEM_ARCHITECTURE, SEM_SNOW_ICE):
                samples["tantal_stone_or_wood"].append({
                    "hash": h_hex, "name": nm, "mats": mats[:3], "sem": SEM_NAMES[sem_id], "conf": conf
                })
        if sem_id == SEM_GLOWING_FLORA and len(samples["uraya_glowing_flora"]) < 20:
            samples["uraya_glowing_flora"].append({
                "hash": h_hex, "name": nm, "mats": mats[:3], "conf": conf
            })
        if sem_id in (SEM_CHAR_EYE, SEM_CHAR_HAIR, SEM_CHAR_SKIN) and len(samples["char_eye_hair_skin"]) < 20:
            samples["char_eye_hair_skin"].append({
                "hash": h_hex, "name": nm, "mats": mats[:3], "sem": SEM_NAMES[sem_id], "conf": conf
            })

    rows.sort(key=lambda r: r[0])

    # Write semantic_mat.bin
    out_bin = pathlib.Path(args.out_bin)
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    with open(out_bin, "wb") as f:
        f.write(struct.pack("<4sIII", b"XCSM", 1, len(rows), 0))
        for h_u64, sem_id, conf, flags in rows:
            f.write(struct.pack("<QBBH", h_u64, sem_id, conf, flags))

    # Validate against real scene scan merged JSONs
    scene_val = {}
    for sp in args.scene_scans:
        p = pathlib.Path(sp)
        if not p.is_file():
            continue
        sj = json.loads(p.read_text(encoding="utf-8"))
        grps = sj.get("groups", [])
        tot_g = len(grps)
        cls_g = 0
        by_sem = collections.Counter()
        by_pk = collections.defaultdict(lambda: [0, 0])
        for g in grps:
            pk = str(g.get("pass_kind", 0))
            by_pk[pk][1] += 1
            best_sem, best_conf = SEM_UNKNOWN, -1
            for tx in g.get("textures", []):
                th = (tx.get("content_hash") or tx.get("hash") or "").lower()
                if th in hash_to_sem:
                    s_id, s_cf = hash_to_sem[th]
                    if s_id != SEM_UNKNOWN and s_cf > best_conf:
                        best_sem, best_conf = s_id, s_cf
            by_sem[SEM_NAMES[best_sem]] += 1
            if best_sem != SEM_UNKNOWN:
                cls_g += 1
                by_pk[pk][0] += 1
        scene_val[p.name] = {
            "total_groups": tot_g,
            "classified_groups": cls_g,
            "coverage_pct": round(100.0 * cls_g / max(tot_g, 1), 2),
            "by_pass_kind": {k: {"classified": v[0], "total": v[1]} for k, v in sorted(by_pk.items())},
            "by_semantic": dict(by_sem.most_common()),
        }

    # Check Tantal Wood false-positive audit explicitly
    tantal_wood = []
    for h_hex, entry in hashes.items():
        m_list = entry.get("maps") or []
        src = (entry.get("source") or "").lower()
        if "ma15a" in m_list or "ma16a" in m_list or src.startswith(("ma15a", "ma16a")):
            s_id, s_cf = hash_to_sem.get(h_hex.lower(), (0, 0))
            if s_id == SEM_WOOD_BARK:
                tantal_wood.append({"hash": h_hex, "name": entry.get("name", ""), "mats": (entry.get("materials") or [])[:3], "conf": s_cf})

    total_n = len(rows)
    classified_n = total_n - cat_counts["Unknown"]
    report = {
        "schema": "xc2.semantic_mat_report.v1",
        "hash_dict_path": str(hd_path),
        "out_bin_path": str(out_bin),
        "out_bin_bytes": out_bin.stat().st_size,
        "total_hashes": total_n,
        "classified_hashes": classified_n,
        "overall_coverage_pct": round(100.0 * classified_n / max(total_n, 1), 2),
        "high_conf_hashes": sum(high_conf_counts.values()),
        "high_conf_pct": round(100.0 * sum(high_conf_counts.values()) / max(total_n, 1), 2),
        "taxonomy": {str(k): v for k, v in SEM_NAMES.items()},
        "category_counts": dict(cat_counts.most_common()),
        "high_conf_category_counts": dict(high_conf_counts.most_common()),
        "tantal_wood_audit_count": len(tantal_wood),
        "tantal_wood_samples": tantal_wood[:15],
        "scene_scan_validation": scene_val,
        "top_unclassified_tokens": unclassified_tokens.most_common(40),
        "per_map_coverage": {
            k: {"classified": v[0], "total": v[1], "pct": round(100.0 * v[0] / max(v[1], 1), 1)}
            for k, v in sorted(map_cov.items())
        },
        "validation_samples": samples,
    }

    out_rep = pathlib.Path(args.out_report)
    out_rep.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")

    print(f"Wrote {out_bin} ({out_bin.stat().st_size:,} B, {total_n:,} entries)")
    print(f"Coverage: {classified_n:,}/{total_n:,} ({report['overall_coverage_pct']}%) | high-conf (>=180): {report['high_conf_hashes']:,} ({report['high_conf_pct']}%)")
    print("Categories:", dict(cat_counts.most_common()))
    print("Tantal Wood count:", len(tantal_wood), "sample:", [x["name"] for x in tantal_wood[:8]])
    print("Scene scan validation:", json.dumps(scene_val, indent=2))
    print("Top 25 unclassified tokens:", unclassified_tokens.most_common(25))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
