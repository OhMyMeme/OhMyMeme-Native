import json
import importlib
import os
import shutil
import struct
import sys
import tempfile
from pathlib import Path

from PIL import Image


PROJECT_ROOT = Path(__file__).resolve().parent.parent
SOURCE_ROOT = Path(
    os.environ.get("OHMYMEME_PYTHON_ROOT", PROJECT_ROOT.parent / "表情包管理器")
)
FIXTURE_ROOT = PROJECT_ROOT / "contracts" / "fixtures" / "python-oracle"


def reset_fixture_root():
    resolved = FIXTURE_ROOT.resolve()
    resolved.relative_to(PROJECT_ROOT.resolve())
    if resolved.exists():
        shutil.rmtree(resolved)
    (resolved / "cache").mkdir(parents=True)


def make_images(cache_dir):
    static = Image.new("RGBA", (4, 3), (255, 0, 0, 128))
    static.save(cache_dir / "a.png")

    frame_a = Image.new("RGBA", (3, 2), (0, 255, 0, 255))
    frame_b = Image.new("RGBA", (3, 2), (0, 0, 255, 255))
    frame_a.save(
        cache_dir / "b.gif",
        save_all=True,
        append_images=[frame_b],
        duration=100,
        loop=0,
    )
    frame_a.save(
        cache_dir / "c.webp",
        save_all=True,
        append_images=[frame_b],
        duration=100,
        loop=0,
        lossless=True,
    )
    for path in cache_dir.iterdir():
        os.utime(path, (1_700_000_000, 1_700_000_000))


def make_stg3_delta_fixtures(stego_module):
    fixture_dir = FIXTURE_ROOT / "stg3-delta"
    fixture_dir.mkdir()
    originals = {
        "rgb": Image.new("RGB", (9, 7)),
        "rgba": Image.new("RGBA", (9, 7)),
        "l": Image.new("L", (9, 7)),
    }
    for y in range(7):
        for x in range(9):
            originals["rgb"].putpixel(
                (x, y), ((x * 31 + y * 7) % 256, (x * 11 + y * 29) % 256, (x * 19 + y * 13) % 256)
            )
            originals["rgba"].putpixel(
                (x, y), ((x * 17 + y * 23) % 256, (x * 37 + y * 5) % 256, (x * 3 + y * 41) % 256, (x * 43 + y * 47) % 256)
            )
            originals["l"].putpixel((x, y), (x * 29 + y * 31) % 256)

    mode_sources = {1: "rgb", 2: "rgb", 3: "rgba", 4: "rgba", 5: "l", 6: "l"}
    for mode, source_name in mode_sources.items():
        source = fixture_dir / f"{source_name}.png"
        if not source.exists():
            originals[source_name].save(source)
        with tempfile.NamedTemporaryFile(suffix=".gif", delete=False) as temporary:
            base_path = Path(temporary.name)
        try:
            originals[source_name].convert("P", palette=Image.ADAPTIVE, colors=256).save(
                base_path, format="GIF", optimize=True
            )
            gif_bytes = base_path.read_bytes()
            original_bytes = source.read_bytes()
            candidates = dict(stego_module._candidates(gif_bytes, str(source), original_bytes))
            carrier = fixture_dir / f"mode-{mode}.gif"
            carrier.write_bytes(gif_bytes + stego_module.MAGIC + struct.pack("B", mode) + candidates[mode])
            stego_module.decode(
                str(carrier), str(fixture_dir / f"mode-{mode}-expected.png"), quiet=True
            )
        finally:
            base_path.unlink(missing_ok=True)


def normalize_rows(rows):
    keys = (
        "id",
        "filename",
        "file_hash",
        "original_name",
        "width",
        "height",
        "file_size",
        "mime_type",
        "sort_order",
        "stego_of_hash",
        "from_stego",
        "is_animated",
    )
    return [{key: row.get(key) for key in keys} for row in rows]


def main():
    reset_fixture_root()
    sys.path.insert(0, str(SOURCE_ROOT))

    from src.config import Config
    from src.database import MemeDB
    from src import crypto_util, manifest
    from src.gif_stego import decode, make_stego_gif

    stego_module = importlib.import_module("src.gif_stego")

    cache_dir = FIXTURE_ROOT / "cache"
    make_images(cache_dir)
    make_stg3_delta_fixtures(stego_module)

    db = MemeDB(FIXTURE_ROOT / "memes.db")
    first = db.add_meme(
        "a.png",
        "a" * 64,
        4,
        3,
        (cache_dir / "a.png").stat().st_size,
        "image/png",
        "Alpha",
        ["cat", "smile"],
        is_animated=0,
    )
    second = db.add_meme(
        "b.gif",
        "b" * 64,
        3,
        2,
        (cache_dir / "b.gif").stat().st_size,
        "image/gif",
        "Beta",
        ["cat", "animated"],
        is_animated=1,
    )
    third = db.add_meme(
        "c.webp",
        "c" * 64,
        3,
        2,
        (cache_dir / "c.webp").stat().st_size,
        "image/webp",
        "Gamma",
        ["animated"],
        from_stego=1,
        is_animated=1,
    )
    db.add_meme(
        "legacy-carrier.gif",
        "d" * 64,
        3,
        2,
        1,
        "image/gif",
        "Hidden carrier",
        stego_of_hash="c" * 64,
        is_animated=1,
    )
    db.toggle_favorite(first)
    root_collection = db.create_collection("Examples")
    child_collection = db.create_collection("Animated", root_collection)
    db.add_to_collection(first, root_collection)
    db.add_to_collection(second, child_collection)
    db.add_to_collection(third, child_collection)
    db.reorder_memes([third, first, second])
    db.record_use(second)
    conn = db._get_conn()
    conn.execute(
        "UPDATE memes SET created_at='2026-01-02 03:04:05', "
        "updated_at='2026-01-02 03:04:05'"
    )
    conn.execute("UPDATE recent_uses SET used_at='2026-01-03 04:05:06'")
    conn.commit()

    class FixtureConfig:
        data_dir = FIXTURE_ROOT
        cache_dir = FIXTURE_ROOT / "cache"

    manifest.get_config = lambda: FixtureConfig()
    manifest.get_db = lambda: db
    manifest.build()

    original_urandom = crypto_util.os.urandom
    original_has_crypto = crypto_util.HAS_CRYPTO
    crypto_util.os.urandom = lambda count: bytes(range(count))
    try:
        crypto_util.HAS_CRYPTO = True
        fernet = crypto_util.encrypt_data("native-secret", "fixture-machine")
        crypto_util.HAS_CRYPTO = False
        xor = crypto_util.encrypt_data("native-secret", "fixture-machine")
    finally:
        crypto_util.os.urandom = original_urandom
        crypto_util.HAS_CRYPTO = original_has_crypto

    config_path = FIXTURE_ROOT / "legacy-config.json"
    cfg = Config(config_path)
    cfg.set("hotkey", "Ctrl+Shift+N")
    cfg.set("grouping_mode", "manual")
    cfg._data["ftp_password"] = fernet
    cfg._data["webdav_password"] = xor
    cfg.save()

    stego_path = FIXTURE_ROOT / "stg3-carrier.gif"
    restored_path = FIXTURE_ROOT / "stg3-restored.png"
    make_stego_gif(str(cache_dir / "a.png"), str(stego_path), quiet=True)
    decode(str(stego_path), str(restored_path), quiet=True)

    oracle = {
        "ids": {"first": first, "second": second, "third": third},
        "search_all": normalize_rows(db.search(limit=100)),
        "search_cat": normalize_rows(db.search(tags=["cat"], limit=100)),
        "search_animated": normalize_rows(db.search(animated=True, limit=100)),
        "search_static": normalize_rows(db.search(animated=False, limit=100)),
        "favorites": normalize_rows(db.search(favorite_only=True, limit=100)),
        "recent": normalize_rows(db.get_recent()),
        "collections": db.get_collections(),
        "root_collection_count": db.count_collection_tree(root_collection),
        "crypto": {
            "machine_id": "fixture-machine",
            "plaintext": "native-secret",
            "fernet": fernet,
            "xor": xor,
        },
        "stg3": {
            "original_size": (cache_dir / "a.png").stat().st_size,
            "restored_size": restored_path.stat().st_size,
            "restored_matches_original": restored_path.read_bytes()
            == (cache_dir / "a.png").read_bytes(),
        },
    }
    (FIXTURE_ROOT / "oracle.json").write_text(
        json.dumps(oracle, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    db.close()


if __name__ == "__main__":
    main()
