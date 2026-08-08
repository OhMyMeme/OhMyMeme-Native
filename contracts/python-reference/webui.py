"""PyWebView 现代化 UI 窗口管理器 + JS API"""

import io
import logging
import os
import platform
import shutil
import socket
import threading
import time
import uuid
from datetime import datetime
from pathlib import Path

# WSL 环境强制软件渲染（必须在导入 webview/GUI 之前设置）
if platform.system() == "Linux":
    try:
        with open("/proc/version", "r", encoding="utf-8") as _f:
            if "microsoft" in _f.read().lower():
                os.environ["MESA_LOADER_DRIVER_OVERRIDE"] = "llvmpipe"
                os.environ["LIBGL_ALWAYS_SOFTWARE"] = "1"
                os.environ["VK_ICD_FILENAMES"] = ""
    except Exception:
        pass

# 仅核显禁用 WebView2 GPU 合成，独显保持硬件加速避免 CPU 滥用
if platform.system() == "Windows":
    from .platform_util import is_integrated_gpu

    if is_integrated_gpu():
        logging.getLogger(__name__).debug(
            "integrated GPU detected, disable gpu compositing"
        )
        _wv2_args = os.environ.get("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", "")
        if "--disable-gpu-compositing" not in _wv2_args:
            os.environ["WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS"] = (
                f"{_wv2_args} --disable-gpu-compositing".strip()
            )

try:
    from PIL import Image as PILImage

    HAS_PIL = True
except ImportError:
    HAS_PIL = False

try:
    import webview

    HAS_WEBVIEW = True
except ImportError:
    HAS_WEBVIEW = False

try:
    import bottle

    HAS_BOTTLE = True
except ImportError:
    HAS_BOTTLE = False

from . import adb_util, qqnt_extract, updater
from . import sync as sync_module
from .clipboard_util import (
    convert_image_mode_1,
    convert_image_mode_2,
    convert_image_mode_3,
    copy_image_to_clipboard,
    start_file_drag,
)
from .config import get_config
from .database import get_db
from .manifest import build as build_manifest

logger = logging.getLogger(__name__)

# 内存日志缓冲：固定收集 DEBUG 级日志，供设置页"导出日志"
_LOG_BUFFER = []
_LOG_LOCK = threading.Lock()
_LOG_MAX = 5000


class _LogBufferHandler(logging.Handler):
    """把 DEBUG 级日志缓存在内存中（限量 5000 条）"""

    def emit(self, record):
        try:
            line = self.format(record)
        except Exception:
            line = record.getMessage()
        with _LOG_LOCK:
            _LOG_BUFFER.append(line)
            if len(_LOG_BUFFER) > _LOG_MAX:
                del _LOG_BUFFER[: len(_LOG_BUFFER) - _LOG_MAX]


def install_log_buffer():
    """挂载内存日志缓冲，根 logger 固定 DEBUG（控制台级别由 main 控制）"""
    root = logging.getLogger()
    root.setLevel(logging.DEBUG)
    handler = _LogBufferHandler()
    handler.setLevel(logging.DEBUG)
    handler.setFormatter(logging.Formatter("[%(levelname)s] %(name)s: %(message)s"))
    root.addHandler(handler)
    return handler


install_log_buffer()

HTML_DIR = Path(__file__).resolve().parent / "webui"

# ─── 工具函数  ───


def _strip_url_modifiers(url: str) -> str:
    """去掉图片 URL 中的 @ 修饰参数，返回原图 URL"""
    from urllib.parse import urlparse, urlunparse

    parsed = urlparse(url)
    if "@" in parsed.path:
        clean_path = parsed.path[: parsed.path.index("@")]
    else:
        clean_path = parsed.path
    return urlunparse(
        (
            parsed.scheme,
            parsed.netloc,
            clean_path,
            parsed.params,
            parsed.query,
            parsed.fragment,
        )
    )


def _check_connectivity() -> dict:
    """检查互联网连接，返回 {ok, latency}"""
    import socket as _socket

    hosts = [("baidu.com", 80), ("www.baidu.com", 443)]
    for host, port in hosts:
        try:
            t0 = time.time()
            s = _socket.create_connection((host, port), timeout=3)
            s.close()
            latency = int((time.time() - t0) * 1000)
            return {"ok": True, "latency": f"{latency}ms"}
        except Exception:
            continue
    return {"ok": False, "latency": ""}


def _is_source_collection_name(name):
    """判断是否为 QQ 或快捷收藏来源分组"""
    return name == "快捷收藏" or name.startswith("QQ收藏 - ")


class JsApi:
    """暴露给前端的 JS API"""

    def __init__(self, webui):
        self._webui = webui
        self._cfg = get_config()
        self._db = get_db()

    def search_memes(
        self, keyword: str = "", tags: list = None, collection_id: int = None
    ) -> list:
        if tags is not None and len(tags) == 0:
            tags = None
        fav_only = collection_id == -2
        recent_only = collection_id == -3
        animated = (
            True if collection_id == -5 else False if collection_id == -4 else None
        )
        cid = None if fav_only or recent_only or animated is not None else collection_id
        if recent_only:
            rows = self._db.get_recent(200)
        else:
            rows = self._db.search(
                keyword=keyword,
                tags=tags,
                collection_id=cid,
                favorite_only=fav_only,
                animated=animated,
                limit=200,
            )
        favorited_ids = set()
        try:
            conn = self._db._get_conn()
            fav_rows = conn.execute("SELECT meme_id FROM favorites").fetchall()
            favorited_ids = {r[0] for r in fav_rows}
        except Exception:
            pass
        auto_gif = self._cfg.get("auto_play_gif", True)
        result = []
        for r in rows:
            fname = r["filename"].lower()
            is_gif = r.get("mime_type", "").endswith("gif") or fname.endswith(".gif")
            is_animated = bool(r.get("is_animated", 0))
            oname = r.get("original_name", "")
            if not oname:
                oname = os.path.splitext(r["filename"])[0]
            result.append(
                {
                    "id": r["id"],
                    "filename": r["filename"],
                    "name": oname,
                    "file_hash": r.get("file_hash", ""),
                    "from_stego": r.get("from_stego", 0),
                    "width": r.get("width", 0),
                    "height": r.get("height", 0),
                    "mime_type": r.get("mime_type", ""),
                    "is_gif": is_gif,
                    "is_animated": is_animated,
                    "favorited": r["id"] in favorited_ids,
                    "auto_play_gif": auto_gif,
                }
            )
        return result

    def get_tags(self) -> list:
        return self._db.get_all_tags()

    def get_init_data(self) -> dict:
        """批返回初始化所需数据，减少 JS bridge 往返"""
        q = ""
        tags = None
        collection_id = None
        fav_only = False
        rows = self._db.search(
            keyword=q,
            tags=tags,
            collection_id=collection_id,
            favorite_only=fav_only,
            limit=200,
        )
        favorited_ids = set()
        try:
            conn = self._db._get_conn()
            fav_rows = conn.execute("SELECT meme_id FROM favorites").fetchall()
            favorited_ids = {r[0] for r in fav_rows}
        except Exception:
            pass
        auto_gif = self._cfg.get("auto_play_gif", True)
        memes = []
        for r in rows:
            fname = r["filename"].lower()
            is_gif = r.get("mime_type", "").endswith("gif") or fname.endswith(".gif")
            is_animated = bool(r.get("is_animated", 0))
            oname = r.get("original_name", "")
            if not oname:
                oname = os.path.splitext(r["filename"])[0]
            memes.append(
                {
                    "id": r["id"],
                    "filename": r["filename"],
                    "name": oname,
                    "file_hash": r.get("file_hash", ""),
                    "from_stego": r.get("from_stego", 0),
                    "width": r.get("width", 0),
                    "height": r.get("height", 0),
                    "mime_type": r.get("mime_type", ""),
                    "is_gif": is_gif,
                    "is_animated": is_animated,
                    "favorited": r["id"] in favorited_ids,
                    "auto_play_gif": auto_gif,
                }
            )
        collections = self._visible_collections()
        return {
            "memes": memes,
            "tags": self._db.get_all_tags(),
            "collections": collections,
        }

    def copy_meme(self, meme_id: int) -> bool:
        # 复制表情到剪贴板；copy_resize_mode: 0不处理 1webp缩放 2转gif 3转gif隐写原图
        row = self._db.get_by_id(meme_id)
        if not row:
            return False
        path = self._find_meme_file(row["filename"])
        if not path:
            return False
        resize_mode = int(self._cfg.get("copy_resize_mode", 1) or 0)
        resize_max = int(self._cfg.get("copy_resize_max", 200) or 200)
        match resize_mode:
            case 1:
                path = convert_image_mode_1(path, resize_max) or path
            case 2:
                path = convert_image_mode_2(path, resize_max) or path
            case 3:
                path = convert_image_mode_3(path, resize_max) or path
        ok = copy_image_to_clipboard(path)
        if ok:
            self._db.record_use(meme_id)
            self._webui.schedule_hide()
        return ok

    def begin_external_drag(self, meme_id: int) -> dict:
        """把表情作为原始文件拖放到 Windows 外部应用"""
        row = self._db.get_by_id(meme_id)
        if not row:
            return {"ok": False, "dropped": False, "error": "meme_not_found"}
        path = self._webui._find_meme_file(row["filename"])
        window = getattr(self._webui, "_window", None)
        native = getattr(window, "native", None) if window else None
        result = start_file_drag(native, path)
        if result.get("dropped"):
            self._db.record_use(meme_id)
            self._webui.hide()
        return result

    def toggle_favorite(self, meme_id: int) -> bool:
        return self._db.toggle_favorite(meme_id)

    def is_favorite(self, meme_id: int) -> bool:
        return self._db.is_favorite(meme_id)

    def rename_meme(self, meme_id: int, new_name: str) -> bool:
        if not new_name:
            return False
        try:
            self._db.update_meme(meme_id, original_name=new_name)
            build_manifest()
            return True
        except Exception as e:
            logging.getLogger(__name__).error(f"rename error: {e}")
            return False

    def delete_meme(self, meme_id: int) -> bool:
        import os

        row = self._db.get_by_id(meme_id)
        if not row:
            return False
        file_path = self._find_meme_file(row["filename"])
        if file_path:
            try:
                os.remove(file_path)
            except Exception:
                pass
        thumb_dir = self._cfg.thumbnail_dir
        for f in thumb_dir.glob(f"{meme_id}_*.png"):
            try:
                f.unlink()
            except Exception:
                pass
        if hasattr(self._webui, "_file_cache"):
            self._webui._file_cache.pop(row["filename"], None)
        self._db.delete_meme(meme_id)
        build_manifest()
        return True

    def _build_collection_tree(self, parent_id=None, hide_sources=False) -> list:
        raw = self._db.get_collections()
        result = []
        for cid, name, pid, _ in raw:
            if pid != parent_id:
                continue
            if parent_id is None and hide_sources and _is_source_collection_name(name):
                continue
            cnt = self._db.count_collection_tree(cid)
            children = self._build_collection_tree(parent_id=cid, hide_sources=False)
            item = {"id": cid, "name": name, "count": cnt}
            if children:
                item["children"] = children
            result.append(item)
        return result

    def _visible_collections(self) -> list:
        """按分组模式返回主窗口需要显示的分组"""
        recent = {
            "id": -3,
            "name": "最近使用",
            "count": len(self._db.get_recent(9999)),
            "always_show": True,
        }
        mode = self._cfg.get("grouping_mode", "auto")
        if mode == "manual":
            return [recent] + self._build_collection_tree()
        automatic = [
            {
                "id": -5,
                "name": "动图",
                "count": self._db.count(animated=True),
                "always_show": True,
            },
            {
                "id": -4,
                "name": "普通表情",
                "count": self._db.count(animated=False),
                "always_show": True,
            },
        ]
        return [recent] + automatic + self._build_collection_tree(hide_sources=True)

    def get_collections(self) -> list:
        return self._visible_collections()

    def get_child_collections(self, parent_id: int) -> list:
        return self._db.get_child_collections(parent_id)

    def add_to_collection(self, meme_id: int, name: str) -> bool:
        cid = self._db.create_collection(name)
        if cid < 0:
            return False
        self._db.add_to_collection(meme_id, cid)
        return True

    def add_to_existing_collection(self, meme_id: int, collection_id: int) -> bool:
        try:
            self._db.add_to_collection(meme_id, collection_id)
            return True
        except Exception:
            return False

    def reorder_memes(self, meme_ids: list) -> bool:
        try:
            self._db.reorder_memes(meme_ids)
            return True
        except Exception:
            return False

    def reorder_collections(self, collection_ids: list) -> bool:
        try:
            self._db.reorder_collections(collection_ids)
            return True
        except Exception:
            return False

    def delete_collection(self, collection_id: int) -> bool:
        try:
            self._db.delete_collection(collection_id)
            return True
        except Exception:
            return False

    def create_subcollection(self, name: str, parent_id: int) -> dict:
        depth = self._db.get_collection_depth(parent_id)
        if depth >= 1:
            return {"ok": False, "error": "最大支持1层小分组"}
        cid = self._db.create_collection(name, parent_id=parent_id)
        if cid < 0:
            return {"ok": False}
        return {"ok": True, "id": cid}

    def record_meme_use(self, meme_id: int) -> bool:
        try:
            self._db.record_use(meme_id)
            return True
        except Exception:
            return False

    def remove_from_recent(self, meme_id: int) -> bool:
        try:
            self._db.remove_from_recent(meme_id)
            return True
        except Exception:
            return False

    def remove_from_collection(self, meme_id: int, collection_id: int) -> bool:
        self._db.remove_from_collection(meme_id, collection_id)
        return True

    def log(self, msg, level="info"):
        """供前端输出调试日志到终端"""
        getattr(logger, level, logger.info)(msg)

    def rescan_cache(self) -> bool:
        self._webui.scan_cache()
        return True

    def check_update(self, debug: bool = False) -> dict:
        """检查更新，返回版本信息 + 是否建议更新"""
        from . import __version__ as cur_ver

        info = updater.check_latest()
        info["current"] = cur_ver
        if debug or self._webui._update_debug:
            info["has_update"] = True
        return info

    def start_download(self, url: str) -> bool:
        return updater.start_download(url)

    def get_download_progress(self) -> dict:
        return updater.get_download_progress()

    def run_downloaded_installer(self) -> bool:
        ok = updater.run_downloaded_installer()
        if ok:
            self._webui._schedule_quit()
        return ok

    def download_update(self, url: str) -> dict:
        """同步下载（旧版，保留兼容）"""
        path = updater.download_release(url)
        if not path:
            return {"ok": False, "error": "download failed"}
        ok = updater.run_installer(path)
        return {"ok": ok, "error": "" if ok else "run installer failed"}

    def check_connectivity(self) -> dict:
        return _check_connectivity()

    def download_original_image(self, url: str) -> dict:
        """下载浏览器来源的原始图片，或导入本地文件"""
        s = url.strip()
        # 本地文件：file:// URI 或裸绝对路径
        local_path = None
        if s.startswith("file://"):
            from urllib.parse import unquote, urlparse

            local_path = unquote(urlparse(s).path)
            # Windows: file:///C:/path → /C:/path → 去掉前导 /
            if len(local_path) > 3 and local_path[2] == ":":
                local_path = local_path.lstrip("/")
        elif s.startswith("/") and os.path.isfile(s):
            local_path = s
        elif len(s) > 2 and s[1] == ":" and os.path.isfile(s):
            # Windows 裸路径: C:\Users\...
            local_path = s
        if local_path:
            ids = self._webui._do_import([local_path])
            if ids:
                return {"ok": True, "id": ids[0]}
            return {"ok": False, "error": "导入失败"}

        clean_url = _strip_url_modifiers(s)

        # 网络图片原图下载
        if not self._cfg.get("try_original_image", False):
            return {"ok": False, "error": "功能未启用"}
        conn = _check_connectivity()
        if not conn["ok"]:
            return {"ok": False, "error": "无网络连接"}
        import shutil
        import tempfile
        from urllib.error import URLError
        from urllib.parse import urlparse
        from urllib.request import urlopen

        # 从 URL 路径推断扩展名
        parsed_path = urlparse(clean_url).path
        _, ext = os.path.splitext(parsed_path)
        ext = ext.lower() if ext else ""
        allowed_img_ext = {".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp"}

        # URL 路径无扩展名时，从响应 Content-Type 推断
        need_type = not ext or ext not in allowed_img_ext

        tmp = tempfile.NamedTemporaryFile(delete=False, suffix=".download")
        tmp_path = tmp.name
        tmp.close()
        try:
            with urlopen(clean_url, timeout=15) as resp:
                if need_type:
                    ct = resp.headers.get("Content-Type", "")
                    content_type = ct.split(";")[0].strip()
                    type_map = {
                        "image/gif": ".gif",
                        "image/png": ".png",
                        "image/jpeg": ".jpg",
                        "image/webp": ".webp",
                        "image/bmp": ".bmp",
                    }
                    ext = type_map.get(content_type, ".png")
                with open(tmp_path, "wb") as f:
                    shutil.copyfileobj(resp, f)
            # 重命名为正确扩展名
            final_path = tmp_path + ext
            os.rename(tmp_path, final_path)
            ids = self._webui._do_import([final_path])
            if ids:
                return {"ok": True, "id": ids[0]}
            return {"ok": False, "error": "导入失败"}
        except URLError as e:
            return {"ok": False, "error": f"下载失败: {e.reason}"}
        except Exception as e:
            return {"ok": False, "error": str(e)}
        finally:
            try:
                os.unlink(tmp_path)
            except Exception:
                pass
            try:
                os.unlink(tmp_path + ext)
            except Exception:
                pass

    def get_sync_progress(self) -> dict:
        return sync_module.get_sync_progress()

    def sync_push(self) -> dict:
        try:
            r = sync_module.push()
            r["ok"] = True
            return r
        except Exception as e:
            return {
                "ok": False,
                "error": str(e),
                "failed_files": sync_module.get_sync_progress().get("failed_items", []),
            }

    def sync_pull(self) -> dict:
        try:
            r = sync_module.pull()
            r["ok"] = True
            return r
        except Exception as e:
            return {
                "ok": False,
                "error": str(e),
                "failed_files": sync_module.get_sync_progress().get("failed_items", []),
            }

    def run_auto_sync(self) -> dict:
        """启动时自动同步：根据配置拉取远端索引和/或全量同步"""
        result = {"fetched": False, "synced": False, "error": ""}
        sync_type = self._cfg.get("sync_type", "")
        if not sync_type:
            return result
        try:
            if self._cfg.get("sync_auto_fetch_index", False):
                from .sync import download_index

                data = download_index()
                result["fetched"] = data is not None
            if self._cfg.get("sync_auto_sync", False):
                from .sync import pull

                r = pull()
                result["synced"] = r.get("downloaded", 0) > 0
        except Exception as e:
            result["error"] = str(e)
        return result

    def sync_test(self) -> str:
        try:
            from .sync import sync_test as _test

            return _test()
        except Exception as e:
            return str(e)

    def import_memes(self) -> bool:
        # 通过系统文件对话框选择导入
        try:
            result = webview.windows[0].create_file_dialog(
                webview.FileDialog.OPEN,
                allow_multiple=True,
                file_types=("图片文件 (*.png;*.jpg;*.jpeg;*.gif;*.webp;*.bmp)",),
            )
        except Exception:
            return False
        if not result:
            return False
        self._webui._do_import(result)
        return True

    def import_from_clipboard(self) -> dict:
        import hashlib
        import shutil
        import tempfile

        from PIL import ImageGrab

        try:
            clip = ImageGrab.grabclipboard()
        except Exception:
            return {"ok": False, "error": "读取剪贴板失败"}
        if clip is None:
            return {"ok": False, "error": "剪贴板中没有图片"}
        try:
            if isinstance(clip, list):
                paths = [p for p in clip if os.path.isfile(p)]
                if not paths:
                    return {"ok": False, "error": "剪贴板中没有图片文件"}
                ids = self._webui._do_import(paths)
                if ids:
                    row = self._db.get_by_id(ids[0])
                    orig = row["original_name"] if row else ""
                    return {"ok": True, "id": ids[0], "name": orig or "未命名"}
                return {"ok": True, "id": 0, "name": "未命名"}
            img = clip
            tmp = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
            tmp_path = tmp.name
            tmp.close()
            img.save(tmp_path, "PNG")
            sha256 = hashlib.sha256()
            with open(tmp_path, "rb") as f:
                for chunk in iter(lambda: f.read(65536), b""):
                    sha256.update(chunk)
            fhash = sha256.hexdigest()
            db = self._db
            if db.get_by_hash(fhash):
                os.unlink(tmp_path)
                return {"ok": False, "error": "该图片已存在"}
            cache_dir = self._cfg.cache_dir
            dst = cache_dir / f"{fhash[:16]}.png"
            shutil.move(tmp_path, dst)
            w, h = img.size
            db.add_meme(
                filename=dst.name,
                file_hash=fhash,
                width=w,
                height=h,
                file_size=os.path.getsize(dst),
                mime_type="image/png",
                original_name="",
                is_animated=int(int(getattr(img, "n_frames", 1) or 1) > 1),
            )
            build_manifest()
            row = db.get_by_hash(fhash)
            mid = row["id"] if row else 0
            return {"ok": True, "id": mid, "name": "未命名"}
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def open_settings(self):
        self._webui.open_settings()

    def get_settings(self) -> dict:
        d = self._cfg.to_dict()
        from .platform_util import is_auto_start_enabled

        return {
            "hotkey": d.get("hotkey", "Ctrl+Alt+N"),
            "auto_play_gif": d.get("auto_play_gif", True),
            "try_original_image": d.get("try_original_image", False),
            "grouping_mode": d.get("grouping_mode", "auto"),
            "auto_start": is_auto_start_enabled(),
            "silent_start": d.get("silent_start", False),
            "sync_auto_fetch_index": d.get("sync_auto_fetch_index", False),
            "sync_auto_sync": d.get("sync_auto_sync", False),
            "sync_type": d.get("sync_type", ""),
            "sync_delete_remote": d.get("sync_delete_remote", False),
            "sync_remove_local": d.get("sync_remove_local", False),
            "sync_hide_upload_warning": d.get("sync_hide_upload_warning", False),
            "ftp_host": d.get("ftp_host", ""),
            "ftp_port": d.get("ftp_port", 21),
            "ftp_user": d.get("ftp_user", ""),
            "ftp_password": d.get("ftp_password", ""),
            "ftp_path": d.get("ftp_path", "/"),
            "s3_endpoint": d.get("s3_endpoint", ""),
            "s3_region": d.get("s3_region", ""),
            "s3_bucket": d.get("s3_bucket", ""),
            "s3_access_key": d.get("s3_access_key", ""),
            "s3_secret_key": d.get("s3_secret_key", ""),
            "s3_path": d.get("s3_path", ""),
            "r2_account_id": d.get("r2_account_id", ""),
            "r2_access_key_id": d.get("r2_access_key_id", ""),
            "r2_secret_access_key": d.get("r2_secret_access_key", ""),
            "r2_bucket": d.get("r2_bucket", ""),
            "r2_path": d.get("r2_path", ""),
            "webdav_url": d.get("webdav_url", ""),
            "webdav_user": d.get("webdav_user", ""),
            "webdav_password": d.get("webdav_password", ""),
            "webdav_path": d.get("webdav_path", ""),
            "show_upload_progress": d.get("show_upload_progress", True),
            "show_upload_done": d.get("show_upload_done", True),
            "show_download_progress": d.get("show_download_progress", True),
            "show_download_done": d.get("show_download_done", True),
        }

    def save_settings(self, settings: dict):
        if isinstance(settings, dict):
            if "auto_start" in settings:
                from .platform_util import set_auto_start

                set_auto_start(settings["auto_start"])
            self._cfg.update_from_dict(settings)
            self._cfg.save()
            if "hotkey" in settings:
                self._webui._on_hotkey_change(settings["hotkey"])
            if "quick_collect_hotkey" in settings:
                self._webui._on_quick_collect_hotkey_change(
                    settings["quick_collect_hotkey"]
                )
            if "quick_collect_hotkey" in settings:
                self._webui._on_quick_collect_hotkey_change(
                    settings["quick_collect_hotkey"]
                )

    def reset_settings(self) -> dict:
        self._cfg.reset()
        self._cfg.save()
        hotkey = self._cfg.get("hotkey", "Ctrl+Alt+N")
        self._webui._on_hotkey_change(hotkey)
        quick_hotkey = self._cfg.get("quick_collect_hotkey", "Ctrl+Alt+M")
        self._webui._on_quick_collect_hotkey_change(quick_hotkey)
        from .platform_util import set_auto_start

        set_auto_start(False)
        return {
            "hotkey": hotkey,
            "quick_collect_hotkey": quick_hotkey,
            "auto_play_gif": self._cfg.get("auto_play_gif", True),
            "copy_resize_mode": self._cfg.get("copy_resize_mode", 1),
            "grouping_mode": self._cfg.get("grouping_mode", "auto"),
            "auto_start": False,
            "silent_start": False,
            "sync_auto_fetch_index": False,
            "sync_auto_sync": False,
            "sync_type": "",
            "sync_delete_remote": False,
            "sync_remove_local": False,
            "sync_hide_upload_warning": False,
            "ftp_host": "",
            "ftp_port": 21,
            "ftp_user": "",
            "ftp_password": "",
            "ftp_path": "/",
            "s3_endpoint": "",
            "s3_region": "",
            "s3_bucket": "",
            "s3_access_key": "",
            "s3_secret_key": "",
            "s3_path": "",
            "r2_account_id": "",
            "r2_access_key_id": "",
            "r2_secret_access_key": "",
            "r2_bucket": "",
            "r2_path": "",
            "webdav_url": "",
            "webdav_user": "",
            "webdav_password": "",
            "webdav_path": "",
            "show_upload_progress": True,
            "show_upload_done": True,
            "show_download_progress": True,
            "show_download_done": True,
        }

    def move_window(self, dx: int, dy: int):
        w = self._webui._window
        if w:
            try:
                w.move(w.x + dx, w.y + dy)
            except Exception:
                pass

    def start_window_drag(self, button: int, root_x: int, root_y: int) -> bool:
        """Linux 用 GTK begin_move_drag 合成器拖动；其他平台走增量回退"""
        if platform.system() != "Linux":
            return False
        w = self._webui._window
        if not w:
            return False
        try:
            from gi.repository import Gdk, GLib

            native = getattr(w, "native", None)
            if native is None:
                return False
            # Gdk.CURRENT_TIME(0)：GDK 文档明确允许未知时间时用它，X11 下回填最近
            # 一次真实输入事件时间，Wayland 下该参数不参与合成器拖动
            GLib.idle_add(
                native.begin_move_drag, button, root_x, root_y, Gdk.CURRENT_TIME
            )
            return True
        except Exception:
            return False

    def hide_window(self):
        self._webui.hide()

    def _find_meme_file(self, filename: str) -> str:
        cache_dir = self._cfg.cache_dir
        for root, _, files in os.walk(cache_dir):
            if filename in files:
                return os.path.join(root, filename)
        return ""


# ─── QQNT 直接导入驱动（后台线程 + 状态，供设置页向导轮询） ───

_QQNT_STATE = {
    "status": "idle",  # idle|running|done|cancelled|error
    "task_type": "",
    "progress": 0,
    "message": "",
    "error": "",
    "log": [],
    "result": None,
    "total": 0,
    "processed": 0,
    "imported": 0,
    "duplicates": 0,
    "failed": 0,
    "unrecognized": 0,
    "current_file": "",
}
_QQNT_LOCK = threading.Lock()
_QQNT_CANCEL = False


def _set_qqnt(**kw):
    with _QQNT_LOCK:
        _QQNT_STATE.update(**kw)


def _append_qqnt_log(msg):
    with _QQNT_LOCK:
        _QQNT_STATE["log"] = (_QQNT_STATE["log"] + [msg])[-100:]


def get_qqnt_progress() -> dict:
    with _QQNT_LOCK:
        return dict(_QQNT_STATE)


def cancel_qqnt_import():
    global _QQNT_CANCEL
    _QQNT_CANCEL = True


def start_qqnt_import(
    webui,
    qq_number: str,
    ini_path: str = None,
    userdata_save_path: str = None,
) -> bool:
    global _QQNT_CANCEL
    with _QQNT_LOCK:
        if _QQNT_STATE["status"] == "running":
            return False
        _QQNT_CANCEL = False
        _QQNT_STATE.update(
            status="running",
            progress=0,
            message="准备中",
            error="",
            log=[],
            result=None,
            total=0,
            processed=0,
            imported=0,
            duplicates=0,
            failed=0,
            unrecognized=0,
            current_file="",
        )
    threading.Thread(
        target=_qqnt_import_worker,
        args=(webui, qq_number, ini_path, userdata_save_path),
        daemon=True,
    ).start()
    return True


def _qqnt_import_worker(webui, qq_number, ini_path, userdata_save_path):
    def on_progress(result, record):
        total = result["total"]
        processed = result["processed"]
        pct = int(processed * 100 / total) if total else 100
        _set_qqnt(
            progress=pct,
            message="导入中 %d/%d" % (processed, total),
            total=total,
            processed=processed,
            imported=result["imported"],
            duplicates=result["duplicates"],
            failed=result["failed"],
            unrecognized=result["unrecognized"],
            current_file=os.path.basename(record.get("path", "")),
        )
        if result["items"] and result["items"][-1]["status"] == "failed":
            item = result["items"][-1]
            _append_qqnt_log(
                "失败: %s (%s)"
                % (os.path.basename(item["path"]), item.get("error", ""))
            )

    try:
        result = import_qq_account(
            qq_number,
            webui._cfg,
            get_db(),
            userdata_save_path=userdata_save_path,
            ini_path=ini_path or qqnt_extract.DEFAULT_INI_PATH,
            should_stop=lambda: _QQNT_CANCEL,
            on_progress=on_progress,
        )
        if result["imported"]:
            build_manifest()
        status = "cancelled" if result["cancelled"] else "done"
        message = "已取消" if result["cancelled"] else "导入完成"
        progress = (
            int(result["processed"] * 100 / result["total"]) if result["total"] else 100
        )
        _set_qqnt(
            status=status,
            progress=progress,
            message=message,
            result=result,
            total=result["total"],
            processed=result["processed"],
            imported=result["imported"],
            duplicates=result["duplicates"],
            failed=result["failed"],
            unrecognized=result["unrecognized"],
            current_file="",
        )
        try:
            if webui._window:
                webui._window.evaluate_js(
                    "refreshMemes(); refreshTags(); refreshCollections();"
                )
        except Exception as e:
            logger.warning(f"refresh after QQ import: {e}")
    except Exception as e:
        _set_qqnt(status="error", message="导入失败", error=str(e))


class SettingsApi:
    """暴露给设置窗口的 JS API（仅设置相关方法）"""

    def __init__(self, webui):
        self._webui = webui
        self._cfg = get_config()

    def check_connectivity(self) -> dict:
        return _check_connectivity()

    def get_settings(self) -> dict:
        d = self._cfg.to_dict()
        from .platform_util import is_auto_start_enabled

        return {
            "hotkey": d.get("hotkey", "Ctrl+Alt+N"),
            "auto_play_gif": d.get("auto_play_gif", True),
            "try_original_image": d.get("try_original_image", False),
            "copy_resize_mode": int(d.get("copy_resize_mode", 1) or 0),
            "grouping_mode": d.get("grouping_mode", "auto"),
            "auto_start": is_auto_start_enabled(),
            "silent_start": d.get("silent_start", False),
            "sync_auto_fetch_index": d.get("sync_auto_fetch_index", False),
            "sync_auto_sync": d.get("sync_auto_sync", False),
            "sync_type": d.get("sync_type", ""),
            "sync_delete_remote": d.get("sync_delete_remote", False),
            "sync_remove_local": d.get("sync_remove_local", False),
            "sync_hide_upload_warning": d.get("sync_hide_upload_warning", False),
            "ftp_host": d.get("ftp_host", ""),
            "ftp_port": d.get("ftp_port", 21),
            "ftp_user": d.get("ftp_user", ""),
            "ftp_password": d.get("ftp_password", ""),
            "ftp_path": d.get("ftp_path", "/"),
            "s3_endpoint": d.get("s3_endpoint", ""),
            "s3_region": d.get("s3_region", ""),
            "s3_bucket": d.get("s3_bucket", ""),
            "s3_access_key": d.get("s3_access_key", ""),
            "s3_secret_key": d.get("s3_secret_key", ""),
            "s3_path": d.get("s3_path", ""),
            "r2_account_id": d.get("r2_account_id", ""),
            "r2_access_key_id": d.get("r2_access_key_id", ""),
            "r2_secret_access_key": d.get("r2_secret_access_key", ""),
            "r2_bucket": d.get("r2_bucket", ""),
            "r2_path": d.get("r2_path", ""),
            "webdav_url": d.get("webdav_url", ""),
            "webdav_user": d.get("webdav_user", ""),
            "webdav_password": d.get("webdav_password", ""),
            "webdav_path": d.get("webdav_path", ""),
            "show_upload_progress": d.get("show_upload_progress", True),
            "show_upload_done": d.get("show_upload_done", True),
            "show_download_progress": d.get("show_download_progress", True),
            "show_download_done": d.get("show_download_done", True),
            "qqnt_auto_sync_enabled": d.get("qqnt_auto_sync_enabled", False),
            "qqnt_auto_sync_accounts": d.get("qqnt_auto_sync_accounts", []),
            "qqnt_auto_sync_time": d.get("qqnt_auto_sync_time", "10:00"),
            "qqnt_last_auto_sync_date": d.get("qqnt_last_auto_sync_date", ""),
            "quick_collect_hotkey": d.get("quick_collect_hotkey", "Ctrl+Alt+M"),
        }

    def save_settings(self, settings: dict):
        if isinstance(settings, dict):
            if "auto_start" in settings:
                from .platform_util import set_auto_start

                set_auto_start(settings["auto_start"])
            self._cfg.update_from_dict(settings)
            self._cfg.save()
            if "hotkey" in settings:
                self._webui._on_hotkey_change(settings["hotkey"])
            if "quick_collect_hotkey" in settings:
                self._webui._on_quick_collect_hotkey_change(
                    settings["quick_collect_hotkey"]
                )
            try:
                if len(webview.windows) > 0:
                    webview.windows[0].evaluate_js(
                        "activeCollection=null; refreshMemes(); refreshCollections();"
                    )
            except Exception:
                pass

    def reset_settings(self) -> dict:
        self._cfg.reset()
        self._cfg.save()
        hotkey = self._cfg.get("hotkey", "Ctrl+Alt+N")
        self._webui._on_hotkey_change(hotkey)
        quick_hotkey = self._cfg.get("quick_collect_hotkey", "Ctrl+Alt+M")
        self._webui._on_quick_collect_hotkey_change(quick_hotkey)
        from .platform_util import set_auto_start

        set_auto_start(False)
        try:
            if len(webview.windows) > 0:
                webview.windows[0].evaluate_js(
                    "activeCollection=null; refreshMemes(); refreshCollections();"
                )
        except Exception:
            pass
        return {
            "hotkey": hotkey,
            "quick_collect_hotkey": quick_hotkey,
            "auto_play_gif": self._cfg.get("auto_play_gif", True),
            "copy_resize_mode": self._cfg.get("copy_resize_mode", 1),
            "grouping_mode": self._cfg.get("grouping_mode", "auto"),
            "auto_start": False,
            "silent_start": False,
            "sync_auto_fetch_index": False,
            "sync_auto_sync": False,
            "sync_type": "",
            "sync_delete_remote": False,
            "sync_remove_local": False,
            "sync_hide_upload_warning": False,
            "ftp_host": "",
            "ftp_port": 21,
            "ftp_user": "",
            "ftp_password": "",
            "ftp_path": "/",
            "s3_endpoint": "",
            "s3_region": "",
            "s3_bucket": "",
            "s3_access_key": "",
            "s3_secret_key": "",
            "s3_path": "",
            "r2_account_id": "",
            "r2_access_key_id": "",
            "r2_secret_access_key": "",
            "r2_bucket": "",
            "r2_path": "",
            "webdav_url": "",
            "webdav_user": "",
            "webdav_password": "",
            "webdav_path": "",
            "show_upload_progress": True,
            "show_upload_done": True,
            "show_download_progress": True,
            "show_download_done": True,
        }

    def move_window(self, dx: int, dy: int):
        w = self._webui._settings_window
        if w:
            try:
                w.move(w.x + dx, w.y + dy)
            except Exception:
                pass

    def start_window_drag(self, button: int, root_x: int, root_y: int) -> bool:
        """Linux 用 GTK begin_move_drag 合成器拖动；其他平台走增量回退"""
        if platform.system() != "Linux":
            return False
        w = self._webui._settings_window
        if not w:
            return False
        try:
            from gi.repository import Gdk, GLib

            native = getattr(w, "native", None)
            if native is None:
                return False
            # Gdk.CURRENT_TIME(0)：GDK 文档明确允许未知时间时用它，X11 下回填最近
            # 一次真实输入事件时间，Wayland 下该参数不参与合成器拖动
            GLib.idle_add(
                native.begin_move_drag, button, root_x, root_y, Gdk.CURRENT_TIME
            )
            return True
        except Exception:
            return False

    def start_qq_import(self) -> dict:
        adb_util.start_qq_import()
        return {"ok": True}

    def get_qq_import_progress(self) -> dict:
        return adb_util.get_qq_progress()

    def save_qq_zip(self) -> dict:
        """把生成的 QQ ZIP 通过另存为对话框保存到用户选择的位置"""
        st = adb_util.get_qq_progress()
        if st["status"] != "done" or not st["zip_path"]:
            return {"ok": False, "error": "no zip ready"}
        try:
            result = webview.windows[0].create_file_dialog(
                webview.FileDialog.SAVE,
                allow_multiple=False,
                file_types=("ZIP 文件 (*.zip)",),
            )
        except Exception:
            return {"ok": False, "error": "dialog failed"}
        if not result:
            return {"ok": False, "error": "cancelled"}
        import shutil

        dst = result[0] if isinstance(result, (tuple, list)) else result
        if not dst.lower().endswith(".zip"):
            dst += ".zip"
        src = st["zip_path"]
        shutil.copy2(src, dst)
        try:
            os.unlink(src)
        except OSError:
            pass
        adb_util.reset_qq_import()
        return {"ok": True, "path": dst}

    def open_adb_folder(self) -> bool:
        try:
            adb_util.open_adb_folder()
            return True
        except Exception:
            return False

    def export_logs(self) -> dict:
        """导出本次运行收集的日志（DEBUG 级）到用户选择的位置"""
        win = self._webui._settings_window or (
            webview.windows[0] if webview.windows else None
        )
        if not win:
            return {"ok": False, "error": "no window"}
        try:
            result = win.create_file_dialog(
                webview.FileDialog.SAVE,
                allow_multiple=False,
                save_filename="OhMyMeme-logs.txt",
                file_types=("文本文件 (*.txt)",),
            )
        except Exception as e:
            logger.warning(f"export_logs dialog error: {e!r}")
            return {"ok": False, "error": "dialog failed"}
        if not result:
            return {"ok": False, "error": "cancelled"}
        dst = result[0] if isinstance(result, (tuple, list)) else result
        if not dst.lower().endswith(".txt"):
            dst += ".txt"
        with _LOG_LOCK:
            lines = list(_LOG_BUFFER)
        if not lines:
            return {"ok": False, "error": "no logs"}
        try:
            with open(dst, "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
        except OSError as e:
            return {"ok": False, "error": str(e)}
        return {"ok": True, "path": dst, "count": len(lines)}

    def open_adb_help(self) -> bool:
        try:
            adb_util.open_adb_help()
            return True
        except Exception:
            return False

    def cancel_qq_import(self):
        adb_util.cancel_qq_import()

    def qqnt_check_env(self) -> dict:
        """检查 QQNT 提取环境，返回 get_extract_status 结果"""
        if platform.system() != "Windows":
            return {
                "ok": False,
                "supported": False,
                "error": "unsupported_platform",
                "message": "仅支持 Windows 电脑版 QQ",
                "accounts": [],
            }
        return qqnt_extract.get_extract_status(
            ini_path=self._cfg.get("qqnt_ini_path") or qqnt_extract.DEFAULT_INI_PATH,
            userdata_save_path=self._cfg.get("qqnt_userdata_path") or None,
            fetch_nicknames=False,
        )

    def qqnt_pick_ini(self) -> dict:
        """选择 UserDataInfo.ini，保存到配置并返回环境状态"""
        try:
            result = webview.windows[0].create_file_dialog(
                webview.FileDialog.OPEN,
                allow_multiple=False,
                file_types=("INI Files (*.ini);;All Files (*)",),
            )
        except Exception:
            return {"ok": False}
        if not result:
            return {"ok": False, "cancelled": True}
        path = result[0] if isinstance(result, (tuple, list)) else result
        self._cfg.set("qqnt_ini_path", path)
        self._cfg.set("qqnt_userdata_path", "")
        self._cfg.save()
        return self.qqnt_check_env()

    def qqnt_pick_userdata(self) -> dict:
        """选择用户数据目录，保存到配置并返回环境状态"""
        try:
            result = webview.windows[0].create_file_dialog(
                webview.FileDialog.FOLDER, allow_multiple=False
            )
        except Exception:
            return {"ok": False}
        if not result:
            return {"ok": False, "cancelled": True}
        path = result[0] if isinstance(result, (tuple, list)) else result
        self._cfg.set("qqnt_userdata_path", path)
        self._cfg.save()
        return self.qqnt_check_env()

    def qqnt_start(self, qq_number: str) -> dict:
        """后台导入指定 QQNT 账号的收藏表情"""
        ok = start_qqnt_import(
            self._webui,
            qq_number,
            ini_path=self._cfg.get("qqnt_ini_path") or None,
            userdata_save_path=self._cfg.get("qqnt_userdata_path") or None,
        )
        return {"ok": ok, "error": "" if ok else "已有导入任务正在运行"}

    def qqnt_get_progress(self) -> dict:
        return get_qqnt_progress()

    def qqnt_sync_now(self) -> dict:
        accounts = self._cfg.get("qqnt_auto_sync_accounts", []) or []
        if not accounts:
            return {"ok": False, "error": "请先选择至少一个 QQ 账号"}
        ok = start_qqnt_sync(self._webui, accounts, "manual_sync")
        return {"ok": ok, "error": "" if ok else "已有 QQ 导入任务正在运行"}

    def qqnt_get_sync_status(self) -> dict:
        return get_qqnt_progress()

    def qqnt_cancel(self):
        cancel_qqnt_import()

    def import_memes(self) -> bool:
        try:
            result = webview.windows[0].create_file_dialog(
                webview.FileDialog.OPEN,
                allow_multiple=True,
                file_types=("图片文件 (*.png;*.jpg;*.jpeg;*.gif;*.webp;*.bmp)",),
            )
        except Exception:
            return False
        if not result:
            return False
        self._webui._do_import(result)
        return True

    def close_settings(self):
        self._webui.close_settings()

    def get_current_version(self) -> str:
        from . import __version__

        return __version__

    def check_update(self, debug: bool = False) -> dict:
        from . import __version__ as cur_ver

        info = updater.check_latest()
        info["current"] = cur_ver
        if debug or self._webui._update_debug:
            info["has_update"] = True
        return info

    def start_download(self, url: str) -> bool:
        return updater.start_download(url)

    def get_download_progress(self) -> dict:
        return updater.get_download_progress()

    def run_downloaded_installer(self) -> bool:
        ok = updater.run_downloaded_installer()
        if ok:
            self._webui._schedule_quit()
        return ok

    def download_update(self, url: str) -> dict:
        path = updater.download_release(url)
        if not path:
            return {"ok": False, "error": "download failed"}
        ok = updater.run_installer(path)
        return {"ok": ok, "error": "" if ok else "run installer failed"}

    def get_sync_progress(self) -> dict:
        return sync_module.get_sync_progress()

    def sync_push(self, delete_remote: bool = None) -> dict:
        try:
            r = sync_module.push(delete_remote=delete_remote)
            r["ok"] = True
            return r
        except Exception as e:
            return {
                "ok": False,
                "error": str(e),
                "failed_files": sync_module.get_sync_progress().get("failed_items", []),
            }

    def sync_pull(self, remove_local: bool = None) -> dict:
        try:
            r = sync_module.pull(remove_local=remove_local)
            r["ok"] = True
            # 刷新主窗口数据
            try:
                if len(webview.windows) > 0:
                    webview.windows[0].evaluate_js(
                        "refreshMemes();refreshTags();refreshCollections();"
                    )
            except Exception:
                pass
            return r
        except Exception as e:
            return {
                "ok": False,
                "error": str(e),
                "failed_files": sync_module.get_sync_progress().get("failed_items", []),
            }

    def sync_test(self) -> str:
        try:
            from .sync import sync_test as _test

            return _test()
        except Exception as e:
            return str(e)

    def delete_all_local(self) -> dict:
        """删除本地所有表情包"""
        try:
            db = get_db()
            db.delete_all()
            cache = self._cfg.cache_dir
            if cache.exists():
                for f in cache.iterdir():
                    if f.is_file():
                        f.unlink()
            thumbs = self._cfg.thumbnail_dir
            if thumbs.exists():
                for f in thumbs.iterdir():
                    if f.is_file():
                        f.unlink()
            from .manifest import build as build_manifest

            build_manifest()
            try:
                if len(webview.windows) > 0:
                    webview.windows[0].evaluate_js(
                        "refreshMemes();refreshTags();refreshCollections();"
                    )
            except Exception:
                pass
            return {"ok": True}
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def delete_all_cloud(self) -> dict:
        """删除云端所有表情包"""
        try:
            return sync_module.delete_all_remote()
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def get_remote_orphans(self, delete: bool = False) -> dict:
        """扫描云端孤儿文件；delete=True 时物理删除"""
        try:
            return sync_module.cleanup_remote_orphans(delete=delete)
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def check_sync_status(self) -> dict:
        """比较本地与云端同步状态"""
        try:
            from .sync import download_index

            manifest = download_index()
            if not manifest:
                return {"ok": False, "error": "无法获取远端索引"}
            db = get_db()
            local_rows = db.search(keyword="", tags=None, limit=999999)
            local_count = len(local_rows)
            local_filenames = {r["filename"] for r in local_rows}
            remote_memes = manifest.get("memes", [])
            remote_count = len(remote_memes)
            remote_filenames = {m["filename"] for m in remote_memes}
            local_extra = local_filenames - remote_filenames
            local_missing = remote_filenames - local_filenames
            if not local_extra and not local_missing:
                return {
                    "ok": True,
                    "synced": True,
                    "local_count": local_count,
                    "remote_count": remote_count,
                }
            return {
                "ok": True,
                "synced": False,
                "local_count": local_count,
                "remote_count": remote_count,
                "local_extra": len(local_extra),
                "local_missing": len(local_missing),
            }
        except Exception as e:
            return {"ok": False, "error": str(e)}


def _file_sha256(path):
    """计算文件 SHA-256"""
    import hashlib

    sha = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            sha.update(chunk)
    return sha.hexdigest()


def _try_decode_stego(gif_path):
    """实验性：检测 GIF 隐写并解码还原原图到临时文件；非隐写/失败返回 None"""
    try:
        with open(gif_path, "rb") as f:
            if b"STG3" not in f.read():
                return None
        from .gif_stego import decode as stego_decode
    except Exception as e:
        logger.warning(f"_try_decode_stego detect: {e}")
        return None
    try:
        import glob
        import tempfile

        base = os.path.join(tempfile.gettempdir(), f"ohmm_dec_{uuid.uuid4().hex}")
        stego_decode(gif_path, base, quiet=True)
        cands = [
            c
            for c in glob.glob(base + "*")
            if os.path.isfile(c) and os.path.getsize(c) > 0
        ]
        return cands[0] if cands else None
    except Exception as e:
        logger.warning(f"_try_decode_stego decode: {e}")
        return None


def _image_mime(extension):
    """返回导入图片扩展名对应的 MIME 类型"""
    ext = extension.lower().lstrip(".")
    if ext in {"jpg", "jpeg"}:
        ext = "jpeg"
    return "image/" + (ext or "png")


def _get_or_create_collection(db, name, parent_id=None):
    """按名称和父分组复用分组"""
    for collection_id, collection_name, current_parent_id, _ in db.get_collections():
        if current_parent_id == parent_id and collection_name == name:
            return collection_id
    return db.create_collection(name, parent_id=parent_id)


def flatten_source_collection_subgroups(db):
    """把旧来源类型子分组成员移回来源顶层分组"""
    moved = 0
    collections = db.get_collections()
    source_ids = {
        collection_id
        for collection_id, name, parent_id, _ in collections
        if parent_id is None and _is_source_collection_name(name)
    }
    for child_id, name, parent_id, _ in collections:
        if parent_id not in source_ids or name not in {"普通图片", "动图"}:
            continue
        rows = db.search(collection_id=child_id, limit=999999)
        for row in rows:
            db.add_to_collection(row["id"], parent_id)
            moved += 1
        db.delete_collection(child_id)
    return moved


def import_meme_files(
    records,
    cache_dir,
    db,
    collection_name=None,
    collection_id=None,
    should_stop=None,
    on_progress=None,
):
    """把规范化图片记录导入缓存和数据库，并返回逐项统计"""
    cache_dir = Path(cache_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    if collection_id is None and collection_name:
        collection_id = _get_or_create_collection(db, collection_name)
    result = {
        "total": len(records),
        "processed": 0,
        "imported": 0,
        "duplicates": 0,
        "failed": 0,
        "unrecognized": 0,
        "cancelled": False,
        "meme_ids": [],
        "items": [],
    }
    for record in records:
        if should_stop and should_stop():
            result["cancelled"] = True
            break
        src = record.get("path", "")
        name = record.get("name") or os.path.basename(src)
        extension = (record.get("extension") or "").lower()
        if record.get("status", "recognized") != "recognized" or not extension:
            result["processed"] += 1
            result["unrecognized"] += 1
            result["items"].append(
                {"path": src, "status": "unrecognized", "meme_id": None}
            )
            if on_progress:
                on_progress(dict(result), record)
            continue
        restored = None
        dst = None
        created_dst = False
        try:
            import_path = src
            new_meme_id = None
            if extension == ".gif":
                restored = _try_decode_stego(src)
                if restored:
                    import_path = restored
                    extension = os.path.splitext(restored)[1].lower() or ".png"
            fhash = _file_sha256(import_path)
            existing = db.get_by_hash(fhash)
            if existing:
                meme_id = existing["id"]
                result["duplicates"] += 1
                status = "duplicate"
            else:
                dst = cache_dir / f"{fhash[:16]}{extension}"
                part = Path(str(dst) + ".part")
                try:
                    shutil.copy2(import_path, part)
                    os.replace(part, dst)
                    created_dst = True
                finally:
                    if part.exists():
                        part.unlink()
                width = height = 0
                is_animated = 0
                if HAS_PIL:
                    try:
                        with PILImage.open(import_path) as img:
                            width, height = img.size
                            is_animated = int(int(getattr(img, "n_frames", 1) or 1) > 1)
                    except Exception:
                        pass
                meme_id = db.add_meme(
                    filename=dst.name,
                    file_hash=fhash,
                    width=width,
                    height=height,
                    file_size=os.path.getsize(import_path),
                    mime_type=_image_mime(extension),
                    original_name=os.path.splitext(name)[0],
                    from_stego=1 if restored else 0,
                    is_animated=is_animated,
                )
                new_meme_id = meme_id
                status = "imported"
            if collection_id is not None:
                db.add_to_collection(meme_id, collection_id)
            if new_meme_id is not None:
                result["imported"] += 1
            result["meme_ids"].append(meme_id)
            result["items"].append({"path": src, "status": status, "meme_id": meme_id})
        except Exception as e:
            if "new_meme_id" in locals() and new_meme_id is not None:
                try:
                    db.delete_meme(new_meme_id)
                except Exception:
                    pass
            if created_dst and dst and dst.exists():
                try:
                    dst.unlink()
                except OSError:
                    pass
            result["failed"] += 1
            result["items"].append(
                {"path": src, "status": "failed", "meme_id": None, "error": str(e)}
            )
            logger.error(f"import {src}: {e}")
        finally:
            if restored:
                try:
                    os.unlink(restored)
                except OSError:
                    pass
        result["processed"] += 1
        if on_progress:
            on_progress(dict(result), record)
    return result


def quick_collect_paths(paths, cfg, db):
    """把剪贴板文件加入固定的快捷收藏分组"""
    records = []
    for path in paths or []:
        if not os.path.isfile(path):
            continue
        extension = os.path.splitext(path)[1].lower()
        if extension not in {".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp"}:
            continue
        records.append(
            {
                "path": path,
                "name": os.path.basename(path),
                "extension": extension,
                "status": "recognized",
            }
        )
    if not records:
        return {"ok": False, "error": "剪贴板中没有可识别图片"}
    collection_id = _get_or_create_collection(db, "快捷收藏")
    result = import_meme_files(records, cfg.cache_dir, db, collection_id=collection_id)
    if result["imported"]:
        build_manifest()
    result["ok"] = result["failed"] < result["total"]
    return result


def read_clipboard_image_paths():
    """读取剪贴板中的图片文件或保存内存图片到临时文件"""
    try:
        from PIL import ImageGrab

        clip = ImageGrab.grabclipboard()
    except Exception:
        return []
    if isinstance(clip, list):
        return [path for path in clip if os.path.isfile(path)]
    if clip is None:
        return []
    try:
        import tempfile

        path = os.path.join(tempfile.gettempdir(), f"ohmm_quick_{uuid.uuid4().hex}.png")
        clip.save(path, "PNG")
        return [path]
    except Exception:
        return []


def import_qq_account(
    qq_number,
    cfg,
    db,
    ini_path=None,
    userdata_save_path=None,
    should_stop=None,
    on_progress=None,
):
    """把一个 QQNT 账号的收藏表情只读导入 OhMyMeme"""
    records = qqnt_extract.list_qq_emoji_files(
        qq_number,
        userdata_save_path=userdata_save_path,
        ini_path=ini_path or qqnt_extract.DEFAULT_INI_PATH,
    )
    staging_parent = Path(cfg.data_dir) / "qqnt-import"
    staging_dir = staging_parent / uuid.uuid4().hex
    staging_dir.mkdir(parents=True, exist_ok=True)
    aggregate = {
        "total": len(records),
        "processed": 0,
        "imported": 0,
        "duplicates": 0,
        "failed": 0,
        "unrecognized": 0,
        "cancelled": False,
        "meme_ids": [],
        "items": [],
        "collection": f"QQ收藏 - {qq_number}",
    }
    collection_id = None
    if any(record["status"] == "recognized" for record in records):
        collection_id = _get_or_create_collection(db, aggregate["collection"])
    try:
        for index, record in enumerate(records):
            if should_stop and should_stop():
                aggregate["cancelled"] = True
                break
            if record["status"] != "recognized":
                aggregate["processed"] += 1
                aggregate["unrecognized"] += 1
                aggregate["items"].append(
                    {
                        "path": record["path"],
                        "status": "unrecognized",
                        "meme_id": None,
                    }
                )
            else:
                staged = staging_dir / f"{index:06d}{record['extension']}"
                try:
                    shutil.copy2(record["path"], staged)
                    staged_record = dict(record)
                    staged_record["path"] = str(staged)
                    item_result = import_meme_files(
                        [staged_record],
                        cfg.cache_dir,
                        db,
                        collection_id=collection_id,
                    )
                    for key in ("processed", "imported", "duplicates", "failed"):
                        aggregate[key] += item_result[key]
                    aggregate["meme_ids"].extend(item_result["meme_ids"])
                    for item in item_result["items"]:
                        item["path"] = record["path"]
                    aggregate["items"].extend(item_result["items"])
                except Exception as e:
                    aggregate["processed"] += 1
                    aggregate["failed"] += 1
                    aggregate["items"].append(
                        {
                            "path": record["path"],
                            "status": "failed",
                            "meme_id": None,
                            "error": str(e),
                        }
                    )
            if on_progress:
                on_progress(dict(aggregate), record)
        return aggregate
    finally:
        shutil.rmtree(staging_dir, ignore_errors=True)
        try:
            staging_parent.rmdir()
        except OSError:
            pass


def should_run_qqnt_daily_sync(cfg, now=None):
    """判断当前时间是否需要执行当天 QQ 收藏同步"""
    now = now or datetime.now()
    if not cfg.get("qqnt_auto_sync_enabled", False):
        return False
    if not (cfg.get("qqnt_auto_sync_accounts", []) or []):
        return False
    value = cfg.get("qqnt_auto_sync_time", "10:00") or "10:00"
    try:
        hour, minute = [int(part) for part in value.split(":", 1)]
        if hour not in range(24) or minute not in range(60):
            return False
    except (TypeError, ValueError):
        return False
    if now.strftime("%Y-%m-%d") == cfg.get("qqnt_last_auto_sync_date", ""):
        return False
    return (now.hour, now.minute) >= (hour, minute)


def sync_qqnt_accounts(
    accounts,
    cfg,
    db,
    ini_path=None,
    userdata_save_path=None,
    should_stop=None,
    on_progress=None,
):
    """顺序同步多个 QQNT 账号并隔离单账号失败"""
    aggregate = {
        "accounts_total": len(accounts),
        "accounts_done": 0,
        "failed_accounts": 0,
        "total": 0,
        "processed": 0,
        "imported": 0,
        "duplicates": 0,
        "failed": 0,
        "unrecognized": 0,
        "cancelled": False,
        "account_results": [],
    }
    for account in accounts:
        if should_stop and should_stop():
            aggregate["cancelled"] = True
            break
        try:
            result = import_qq_account(
                account,
                cfg,
                db,
                ini_path=ini_path,
                userdata_save_path=userdata_save_path,
                should_stop=should_stop,
            )
            entry = {"qq": account, "result": result, "error": ""}
            for key in (
                "total",
                "processed",
                "imported",
                "duplicates",
                "failed",
                "unrecognized",
            ):
                aggregate[key] += result.get(key, 0)
            if result.get("cancelled"):
                aggregate["cancelled"] = True
        except Exception as e:
            aggregate["failed_accounts"] += 1
            entry = {"qq": account, "result": None, "error": str(e)}
        aggregate["accounts_done"] += 1
        aggregate["account_results"].append(entry)
        if on_progress:
            on_progress(dict(aggregate), account)
        if aggregate["cancelled"]:
            break
    return aggregate


def start_qqnt_sync(webui, accounts, task_type="manual_sync"):
    """后台启动多账号 QQNT 同步"""
    global _QQNT_CANCEL
    with _QQNT_LOCK:
        if _QQNT_STATE["status"] == "running":
            return False
        _QQNT_CANCEL = False
        _QQNT_STATE.update(
            status="running",
            task_type=task_type,
            progress=0,
            message="准备同步",
            error="",
            log=[],
            result=None,
            total=0,
            processed=0,
            imported=0,
            duplicates=0,
            failed=0,
            unrecognized=0,
            current_file="",
        )
    threading.Thread(
        target=_qqnt_sync_worker,
        args=(webui, list(accounts), task_type),
        daemon=True,
    ).start()
    return True


def _qqnt_sync_worker(webui, accounts, task_type):
    """执行多账号同步并更新共享状态"""
    try:
        result = sync_qqnt_accounts(
            accounts,
            webui._cfg,
            get_db(),
            ini_path=webui._cfg.get("qqnt_ini_path") or None,
            userdata_save_path=webui._cfg.get("qqnt_userdata_path") or None,
            should_stop=lambda: _QQNT_CANCEL,
            on_progress=lambda state, account: _set_qqnt(
                progress=(
                    int(state["accounts_done"] * 100 / state["accounts_total"])
                    if state["accounts_total"]
                    else 100
                ),
                message=f"正在同步 QQ {account}",
                imported=state["imported"],
                duplicates=state["duplicates"],
                failed=state["failed"],
                unrecognized=state["unrecognized"],
            ),
        )
        if result["imported"]:
            build_manifest()
        if (
            task_type == "daily_sync"
            and not result["cancelled"]
            and result["failed_accounts"] == 0
        ):
            last_date = datetime.now().strftime("%Y-%m-%d")
            webui._cfg.set("qqnt_last_auto_sync_date", last_date)
            webui._cfg.save()
        _set_qqnt(
            status="cancelled" if result["cancelled"] else "done",
            progress=100,
            message="同步完成",
            result=result,
            imported=result["imported"],
            duplicates=result["duplicates"],
            failed=result["failed"],
            unrecognized=result["unrecognized"],
        )
        if result["imported"] and webui._window:
            webui._window.evaluate_js(
                "refreshMemes(); refreshTags(); refreshCollections();"
            )
    except Exception as e:
        _set_qqnt(status="error", message="同步失败", error=str(e))


class WebUI:
    """PyWebView UI 管理器"""

    def __init__(self, update_debug: bool = False, silent_start: bool = False):
        self._cfg = get_config()
        self._db = get_db()
        self._window = None
        self._settings_window = None
        self._port = self._find_free_port()
        self._bottle_thread = None
        self._classification_thread = None
        self._qqnt_scheduler_thread = None
        self._qqnt_scheduler_stop = threading.Event()
        self._qqnt_daily_attempt_date = ""
        self._api = JsApi(self)
        self._settings_api = SettingsApi(self)
        self._visible = False
        self._started = False
        self._pending_hide = False
        self._on_hotkey_change_cb = None
        self._on_quick_collect_hotkey_change_cb = None
        self._update_debug = update_debug
        self._silent_start = silent_start

    def set_on_hotkey_change(self, cb):
        self._on_hotkey_change_cb = cb

    def set_on_quick_collect_hotkey_change(self, cb):
        self._on_quick_collect_hotkey_change_cb = cb

    def quick_collect_from_clipboard(self):
        """通过全局快捷键把剪贴板图片收存到固定分组"""
        result = quick_collect_paths(read_clipboard_image_paths(), self._cfg, self._db)
        window = getattr(self, "_window", None)
        if result.get("ok") and result.get("imported") and window:
            try:
                window.evaluate_js(
                    "refreshMemes(); refreshTags(); refreshCollections();"
                )
            except Exception:
                pass
        return result

    # --- 窗口控制（从任何线程调用安全）---

    def show(self):
        self._visible = True
        if self._window:
            try:
                if callable(self._window.show):
                    self._window.show()
                if callable(self._window.focus):
                    self._window.focus()
            except Exception as e:
                logger.warning(f"show window error: {e}")

    def hide(self):
        self._visible = False
        if self._window:
            try:
                self._save_window_position()
                if callable(self._window.hide):
                    self._window.hide()
            except Exception as e:
                logger.warning(f"hide window error: {e}")

    def toggle(self):
        if self._visible:
            self.hide()
        else:
            self.show()

    def toggle_safe(self):
        # show/hide 底层为 Invoke 调度，任意线程调用均安全
        if self._window:
            self.toggle()

    def schedule_hide(self):
        self._pending_hide = True
        if self._window:
            self._run_on_gui(0.1, self._process_pending_hide)

    def _process_pending_hide(self):
        if self._pending_hide:
            self._pending_hide = False
            self.hide()

    def _run_on_gui(self, delay: float, func):
        """延时在 GUI 线程执行（pywebview Window 无 after 方法）"""
        if threading.current_thread() is threading.main_thread() and delay <= 0:
            func()
            return
        t = threading.Timer(delay, func)
        t.daemon = True
        t.start()

    def _schedule_quit(self):
        """更新安装程序启动后，短暂等待并强制结束当前进程（确保 exe 不被占用）"""

        def _force_kill():
            time.sleep(1.5)
            if os.name == "nt":
                try:
                    import ctypes

                    ctypes.windll.kernel32.TerminateProcess(
                        ctypes.windll.kernel32.GetCurrentProcess(), 0
                    )
                except Exception:
                    pass
            os._exit(0)

        threading.Thread(target=_force_kill, daemon=True).start()

    @property
    def is_visible(self) -> bool:
        return self._visible

    # --- 缩略图 ---

    def _get_thumbnail_path(self, meme_id: int, filename: str, size: int = 150) -> str:
        cache_dir = self._cfg.thumbnail_dir
        thumb_path = cache_dir / f"{meme_id}_{size}.png"
        if thumb_path.exists():
            return str(thumb_path)
        meme_path = self._find_meme_file(filename)
        if not meme_path or not HAS_PIL:
            return ""
        try:
            img = PILImage.open(meme_path)
            img.thumbnail((size, size), PILImage.LANCZOS)
            buf = io.BytesIO()
            img.save(buf, "PNG")
            cache_dir.mkdir(parents=True, exist_ok=True)
            thumb_path.write_bytes(buf.getvalue())
            return str(thumb_path)
        except Exception as e:
            logger.warning(f"thumb error {filename}: {e}")
            return ""

    def _find_meme_file(self, filename: str) -> str:
        cache_dir = self._cfg.cache_dir
        direct = cache_dir / filename
        if direct.exists():
            return str(direct)
        if not hasattr(self, "_file_cache"):
            self._file_cache = {}
        if filename in self._file_cache:
            cached = self._file_cache[filename]
            if os.path.exists(cached):
                return cached
        for root, _, files in os.walk(cache_dir):
            if filename in files:
                full = os.path.join(root, filename)
                self._file_cache[filename] = full
                return full
        return ""

    def _do_import(self, file_paths, names=None):
        cfg = get_config()
        db = get_db()
        records = []
        for index, src in enumerate(file_paths):
            name = (
                names[index] if names and index < len(names) else os.path.basename(src)
            )
            extension = os.path.splitext(src)[1].lower() or ".png"
            records.append(
                {
                    "path": src,
                    "name": name,
                    "extension": extension,
                    "status": "recognized",
                }
            )
        result = import_meme_files(records, cfg.cache_dir, db)
        if result["imported"]:
            build_manifest()
        logger.info(f"导入完成: {result['imported']} 个")
        return result["meme_ids"]

    def _on_hotkey_change(self, new_hotkey: str):
        if self._on_hotkey_change_cb:
            self._on_hotkey_change_cb(new_hotkey)

    def _on_quick_collect_hotkey_change(self, new_hotkey: str):
        if self._on_quick_collect_hotkey_change_cb:
            self._on_quick_collect_hotkey_change_cb(new_hotkey)

    # --- Bottle 路由 ---

    def _setup_bottle(self):
        app = bottle.Bottle()

        @app.route("/")
        def index():
            html_path = HTML_DIR / "index.html"
            if html_path.exists():
                return bottle.static_file("index.html", root=str(HTML_DIR))
            return "<h1>OhMyMeme</h1><p>index.html not found</p>"

        @app.route("/settings/")
        def settings_page():
            html_path = HTML_DIR / "settings.html"
            if html_path.exists():
                return bottle.static_file("settings.html", root=str(HTML_DIR))
            return "<h1>设置</h1><p>settings.html not found</p>"

        @app.route("/api/thumb/<meme_id>/<filename>")
        def serve_thumb(meme_id, filename):
            path = self._get_thumbnail_path(int(meme_id), filename)
            if path:
                return bottle.static_file(
                    os.path.basename(path),
                    root=os.path.dirname(path),
                    mimetype="image/png",
                )
            bottle.response.status = 404
            return ""

        @app.route("/api/original/<meme_id>/<filename>")
        def serve_original(meme_id, filename):
            path = self._find_meme_file(filename)
            if path:
                ext = os.path.splitext(filename)[1].lower()
                ctype = {
                    ".png": "image/png",
                    ".jpg": "image/jpeg",
                    ".jpeg": "image/jpeg",
                    ".gif": "image/gif",
                    ".webp": "image/webp",
                }.get(ext, "application/octet-stream")
                return bottle.static_file(
                    os.path.basename(path), root=os.path.dirname(path), mimetype=ctype
                )
            bottle.response.status = 404
            return ""

        @app.route("/api/upload/", method="POST")
        def upload_memes():
            try:
                import json

                data = json.loads(bottle.request.body.read())
                files = data.get("files", []) if isinstance(data, dict) else data
                allowed = {".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp"}
                paths, names = [], []
                for item in files:
                    oname = item.get("name", "")
                    b64 = item.get("data", "")
                    ext = os.path.splitext(oname)[1].lower()
                    if ext not in allowed or not b64:
                        continue
                    import base64
                    import uuid

                    raw = base64.b64decode(b64)
                    tmp = str(self._cfg.cache_dir / f"_upload_{uuid.uuid4().hex}{ext}")
                    with open(tmp, "wb") as f:
                        f.write(raw)
                    paths.append(tmp)
                    base = os.path.splitext(oname)[0]
                    names.append(base)
                if paths:
                    self._do_import(paths, names)
                    for p in paths:
                        try:
                            os.unlink(p)
                        except Exception:
                            pass
                return {"ok": True}
            except Exception as e:
                logger.error(f"upload error: {e}")
                bottle.response.status = 500
                return {"ok": False, "error": str(e)}

        @app.route("/<filepath:path>")
        def static_files(filepath):
            return bottle.static_file(filepath, root=str(HTML_DIR))

        bottle.run(app, host="127.0.0.1", port=self._port, quiet=True)

    # --- 缓存扫描 ---

    def scan_cache(self):
        """扫描本地缓存目录，将已有文件自动注册到数据库"""
        import hashlib

        cache_dir = self._cfg.cache_dir
        db = get_db()
        allowed_ext = {".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp"}
        added = 0
        if not cache_dir.exists():
            logger.debug(f"scan_cache: cache dir not found {cache_dir}")
            return
        for root, _, files in os.walk(cache_dir):
            for fname in files:
                ext = os.path.splitext(fname)[1].lower()
                if ext not in allowed_ext:
                    continue
                fpath = os.path.join(root, fname)
                if "thumbnails" in fpath:
                    continue
                # 跳过由 WebP 动图自动生成的 GIF（同名 .webp 存在即为生成物）
                stem = os.path.splitext(fname)[0]
                if ext == ".gif" and os.path.isfile(os.path.join(root, stem + ".webp")):
                    continue
                if db.get_by_filename(fname):
                    continue
                try:
                    sha256 = hashlib.sha256()
                    with open(fpath, "rb") as f:
                        for chunk in iter(lambda: f.read(65536), b""):
                            sha256.update(chunk)
                    fhash = sha256.hexdigest()
                    if db.get_by_hash(fhash):
                        continue
                    w = h = 0
                    is_animated = 0
                    if HAS_PIL:
                        try:
                            with PILImage.open(fpath) as img:
                                w, h = img.size
                                is_animated = int(
                                    int(getattr(img, "n_frames", 1) or 1) > 1
                                )
                        except Exception:
                            pass
                    mime = f"image/{ext[1:]}" if ext else "image/png"
                    oname = os.path.splitext(fname)[0]
                    db.add_meme(
                        filename=fname,
                        file_hash=fhash,
                        width=w,
                        height=h,
                        file_size=os.path.getsize(fpath),
                        mime_type=mime,
                        original_name=oname,
                        is_animated=is_animated,
                    )
                    added += 1
                except Exception as e:
                    logger.warning(f"scan_cache skip {fname}: {e}")
        if added:
            logger.info(f"缓存扫描完成: 新增 {added} 个文件")
        build_manifest()

    # --- 启动 ---

    def start(self) -> bool:
        if not HAS_WEBVIEW:
            logger.error("pywebview not installed")
            return False
        if not HAS_BOTTLE:
            logger.error("bottle not installed")
            return False

        # 启动 Bottle 服务器
        self._bottle_thread = threading.Thread(target=self._setup_bottle, daemon=True)
        self._bottle_thread.start()
        self._classification_thread = threading.Thread(
            target=self._backfill_animation_types, daemon=True
        )
        self._classification_thread.start()
        self._qqnt_scheduler_thread = threading.Thread(
            target=self._qqnt_scheduler_loop, daemon=True
        )
        self._qqnt_scheduler_thread.start()
        time.sleep(0.3)

        url = f"http://127.0.0.1:{self._port}/"
        wx = self._cfg.get("window_x", -1)
        wy = self._cfg.get("window_y", -1)
        self._window = webview.create_window(
            "OhMyMeme",
            url,
            js_api=self._api,
            width=700,
            height=500,
            x=wx if (wx is not None and wx >= 0) else None,
            y=wy if (wy is not None and wy >= 0) else None,
            resizable=True,
            frameless=True,
            easy_drag=False,
            hidden=self._silent_start,
        )

        self._started = True
        # start() blocks - 在调用线程运行 GUI 循环
        gui = "gtk" if platform.system() == "Linux" else None
        webview.start(debug=False, http_server=False, gui=gui)
        return True

    def _backfill_animation_types(self):
        """后台补齐旧表情的普通/动态分类"""
        try:
            db = get_db()
            updated = db.backfill_animation_types(self._cfg.cache_dir)
            moved = flatten_source_collection_subgroups(db)
            if updated:
                logger.info("表情类型迁移完成: %d", updated)
            if moved:
                build_manifest()
                logger.info("旧来源子分组扁平化完成: %d", moved)
        except Exception as e:
            logger.warning("表情类型迁移失败: %s", e)

    def _qqnt_scheduler_loop(self):
        """轻量检查每日 QQ 同步时间，不监测 QQ 文件目录"""
        while not self._qqnt_scheduler_stop.is_set():
            now = datetime.now()
            today = now.strftime("%Y-%m-%d")
            if self._qqnt_daily_attempt_date != today and should_run_qqnt_daily_sync(
                self._cfg, now
            ):
                accounts = self._cfg.get("qqnt_auto_sync_accounts", []) or []
                if start_qqnt_sync(self, accounts, "daily_sync"):
                    self._qqnt_daily_attempt_date = today
            if self._qqnt_scheduler_stop.wait(30):
                break

    def open_settings(self):
        self._create_settings_window()

    def _create_settings_window(self):
        try:
            if self._settings_window is not None:
                try:
                    self._settings_window.destroy()
                except Exception:
                    pass
                self._settings_window = None

            settings_url = f"http://127.0.0.1:{self._port}/settings/"
            self._settings_window = webview.create_window(
                "设置 - OhMyMeme",
                settings_url,
                js_api=self._settings_api,
                width=460,
                height=560,
                resizable=False,
                frameless=True,
                easy_drag=False,
            )
        except Exception as e:
            logger.warning(f"create settings window error: {e}")

    def close_settings(self):
        if self._settings_window:
            try:
                self._settings_window.destroy()
            except Exception as e:
                logger.warning(f"destroy settings error: {e}")
            self._settings_window = None

    def _save_window_position(self):
        if not self._window:
            return
        try:
            self._cfg.set("window_x", self._window.x)
            self._cfg.set("window_y", self._window.y)
            self._cfg.save()
        except Exception:
            pass

    def stop(self):
        self._qqnt_scheduler_stop.set()
        self._save_window_position()
        if self._window:
            try:
                self._window.destroy()
            except Exception:
                pass
            self._window = None
        if self._settings_window:
            try:
                self._settings_window.destroy()
            except Exception:
                pass
            self._settings_window = None

    @staticmethod
    def _find_free_port() -> int:
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
        s.close()
        return port
