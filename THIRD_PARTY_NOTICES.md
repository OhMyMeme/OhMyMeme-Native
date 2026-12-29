# Third-Party Notices

OhMyMeme Native is distributed under GNU GPL-3.0. The release package also
contains or links the following third-party components. Library license and
notice texts are installed under `resources/licenses`; Microsoft prerequisite
bootstrap packages retain their own embedded Microsoft terms and signatures.

| Component | License | Packaged notice |
| --- | --- | --- |
| Microsoft WebView2 SDK/Loader | Microsoft WebView2 terms | `WebView2-LICENSE.txt`, `WebView2-NOTICE.txt` |
| Microsoft ONNX Runtime GPU Windows 1.26.0 | MIT and bundled third-party terms | `ONNX-Runtime-LICENSE.txt`, `ONNX-Runtime-ThirdPartyNotices.txt` |
| Microsoft ONNX Runtime GenAI CUDA 0.15.2 | MIT and bundled third-party terms | `ONNX-Runtime-GenAI-LICENSE.txt`, `ONNX-Runtime-GenAI-ThirdPartyNotices.txt` |
| NVIDIA CUDA Runtime 12.8.90 | NVIDIA Software License Agreement | `NVIDIA-CUDA-Runtime.txt` |
| NVIDIA cuBLAS 12.8.5.5 | NVIDIA Software License Agreement | `NVIDIA-cuBLAS.txt` |
| NVIDIA cuFFT 11.3.3.83 | NVIDIA Software License Agreement | `NVIDIA-cuFFT.txt` |
| NVIDIA cuDNN 9.8.0.87 | NVIDIA Software License Agreement | `NVIDIA-cuDNN.txt` |
| BAAI BGE-small-zh-v1.5 / Xenova ONNX conversion | MIT | `BGE-small-zh-v1.5.txt` |
| PaddlePaddle PP-OCRv6 medium detection/recognition ONNX | Apache-2.0 | Optional local download; pinned source, revision, license, size, and SHA-256 are recorded in `resources/models/model-assets.json` |
| Google SigLIP2 So400m ONNX conversion | Apache-2.0 | Optional local download; pinned source, revision, license, size, and SHA-256 are recorded in `resources/models/model-assets.json` |
| Qwen3-VL-4B-Instruct ONNX conversion | Apache-2.0 | Optional local download; pinned source, revision, license, size, and SHA-256 are recorded in `resources/models/model-assets.json` |
| BAAI BGE-M3 ONNX conversion | MIT | Optional local download; pinned source, revision, license, size, and SHA-256 are recorded in `resources/models/model-assets.json` |
| Microsoft Edge WebView2 Runtime Bootstrapper | Microsoft Software License Terms | Official Microsoft-signed prerequisite embedded by the release builder |
| Microsoft Visual C++ Redistributable | Microsoft Software License Terms | Official Microsoft-signed prerequisite embedded by the release builder |
| OpenSSL | Apache-2.0 | `OpenSSL.txt` |
| SQLite | Public Domain | `SQLite.txt` |
| libwebp | BSD-3-Clause and patent grant | `libwebp.txt` |
| XZ Utils liblzma | 0BSD | `liblzma.txt` |
| curl/libcurl | curl license | `curl.txt` |
| pugixml | MIT | `pugixml.txt` |
| minizip-ng | zlib license | `minizip-ng.txt` |
| nlohmann/json | MIT | `nlohmann-json.txt` |
| zlib | zlib license | `zlib.txt` |
| bzip2/libbzip2 | bzip2 license | `bzip2.txt` |
| Zstandard | BSD or GPL-2.0 | `zstd.txt` |

The authoritative texts copied into a build come from the hash-locked WebView2
package and the installed vcpkg packages used for that build.
