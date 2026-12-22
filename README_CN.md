# Acuens / image

[English](README.md)

用纯 C99 从零写成的图片文件库：不用 libjpeg、libpng、libwebp、stb，不调用系统图形库，连 libm 也不用。Deflate、
CRC-32、PNG 预测器和 BLAKE3 来自 [acuens/pack](https://github.com/acuens/pack)，这是唯一的依赖，由 `deps.lock`
逐文件锁定。一个静态库（`libacuens_image.a`）、一个头文件（`include/acuens_image.h`，只包含 `<stddef.h>` 与
`<stdint.h>`）、一个命令行程序（`acuens-image`，约 220 KB）；同一份源码还能编译成约 158 KB、零导入的 wasm32
模块，网页不上传图片就能转换、压缩和脱敏。

* **JPEG**：基线、扩展顺序与渐进式，灰度、任意采样因子的 YCbCr、RGB、CMYK 与 YCCK，重启标记，提前结束的文件也能读。
  解码像素与 libjpeg 逐位一致。可写基线或渐进式，Huffman 表按图片现算。
* **PNG**：全部色彩类型与位深、Adam7、tRNS、APNG 的默认图。写出时自动选不丢信息的最小类型，也可用 **2 到 256 色
  调色板**（带透明度与抖动）：照片和图标能缩小 60% 到 70%。
* **WebP**：无损（VP8L）与有损（VP8）双向支持，含透明度，动画取第一帧。解码像素与 libwebp 逐位一致，写出的文件大小
  与它相当。
* **QOI、BMP**（1 到 32 位、RLE、位域）、**ICO / CUR**（一条命令生成多尺寸网站图标）、**PPM / PGM / PAM**。
  TIFF、JPEG XL、AVIF、GIF 能识别，并明确报告不支持。
* **去掉元数据，不动像素**：`strip` 从 JPEG、PNG、WebP 中去除 EXIF、GPS、XMP、IPTC、注释与文本，直接拷贝已编码的
  图像，绝不重新编码。`inspect` 不解码像素就能列出文件里有什么：机型、日期、位置、ICC、DPI、朝向。
* **缩放没有黑边**：Lanczos-3、Mitchell、Catmull-Rom、面积平均、双线性、最近邻；在线性光下以预乘透明度求平均。
  另有裁切、旋转、翻转、补边和 8 种 EXIF 朝向。
* **pHash 与 dHash**：图片缩放或重新压缩后仍能找出同一张。
* **面对恶意输入也安全**：分配内存之前先检查宽、高、像素数与字节数，32 位目标上同样按 64 位计算；解压量绝不超过图片
  自身的大小。
* **处处相同的字节**：全部运算都是整数。GCC、Clang、x86-64、ARM64、wasm32 写出的文件完全一致。

## 安装

从 [releases](https://github.com/acuens/image/releases) 下载对应系统的文件，用 `SHA256SUMS.txt` 核对后直接运行，
无需安装。Windows 只需要 KERNEL32 与 UCRT，Linux 需要 glibc 2.34 或更新，macOS 需要 Apple 芯片与 12 或更新。

## 使用

```sh
acuens-image inspect photo.jpg
acuens-image strip photo.jpg -o clean.jpg
acuens-image compress screenshot.png -o small.png
acuens-image convert photo.png -o photo.webp -q 80
acuens-image convert logo.png -o favicon.ico --sizes 16,32,48,256
acuens-image resize photo.jpg -o thumb.jpg -w 400 -h 400 --mode cover --auto-orient --strip
acuens-image crop scan.png -o part.png --x 100 --y 50 --w 640 --h 480
acuens-image hash a.jpg b.webp
acuens-image --selftest
acuens-image --bench
```

除 `--help` 与 `--version` 外，每个命令都可在任意位置加 `--json`（`"schema": "acuens-image/1"`，单行一个对象，
出错时也一样）。退出码：0 成功，1 出错，2 参数错误。选项、字段和 C API 的实际用法见
[`skills/acuens-image/SKILL.md`](skills/acuens-image/SKILL.md)，内部结构见
[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)。

## 在 C 里使用

```c
#include "acuens_image.h"

aimg_image photo, small;
aimg_enc_opts o;
int rc = aimg_load_file("photo.jpg", NULL, &photo); /* 默认上限：6400 万像素、256 MiB */
if (!rc) {
    rc = aimg_resize(&photo, 800, 800, AIMG_FIT_INSIDE, AIMG_FILTER_LANCZOS3, 0, &small);
    aimg_image_free(&photo);
}
if (!rc) {
    aimg_enc_opts_init(&o, AIMG_FMT_WEBP);
    o.quality = 80;
    rc = aimg_save_file("small.webp", &small, &o); /* 写完整后才出现 */
    aimg_image_free(&small);
}
if (rc) puts(aimg_strerror(rc));
```

内存中的文件用 `aimg_decode`、`aimg_encode`、`aimg_inspect`、`aimg_strip_metadata`。先链接
`libacuens_image.a`，再链接 `libacuens_pack.a`，除 C 标准库外不需要别的。

## 在网页里使用

`./build.sh wasm` 生成 `build/acuens_image.wasm`。它没有导入：用 `{}` 实例化，从 `aimg_wasm_alloc` 取缓冲区，拷入
文件，调用 `aimg_wasm_decode`、`_encode`、`_resize`、`_strip`、`_inspect` 或 `_hash`，再拷出结果。
[`test/wasm_host.mjs`](test/wasm_host.mjs) 演示了全部用法。

## 速度

桌面 CPU 单核，`acuens-image --bench`，1024 x 1024：JPEG 解码 190 MP/s、编码 105，PNG 160 与 11（6 级），WebP 无损
90 与 3，WebP 有损 110 与 6.5，QOI 220 与 185，Lanczos-3 缩小一半 115 MP/s。代码是普通 C99：没有 SIMD、线程或汇编。

## 构建与检查

`./build.sh deps` 按 `deps.lock` 下载 acuens/pack（或使用 `ACUENS_PACK_DIR` 指向的目录）并逐文件校验；`./build.sh`
依次构建、测试、跑基准并审计。测试包括：其他编码器生成的文件、往返、解压炸弹、逐个让内存分配和磁盘写入失败、变异
fuzz、sanitizer、命令行契约、GCC 与 Clang 输出逐字节比较，以及与本机已安装的 Pillow、cjpeg / djpeg、FFmpeg 对
1,500 多张图片的逐像素对拍。审计包括体积、导入、符号、源码、依赖、工作流、隐私、ARM64 与 wasm32。支持 Linux、
macOS、Windows（MSYS2 MinGW-w64）上的 GCC 或 Clang。MIT 许可证。
