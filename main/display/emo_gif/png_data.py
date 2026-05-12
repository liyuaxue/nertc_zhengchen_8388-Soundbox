#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
自动转换目录下所有 PNG 为 LVGL C 数组（依赖 scripts/Image_Converter）。

星座等资源若原图较大，可在转换前统一缩放，例如与万年历运势卡图标槽一致 40×40：

  python png_data.py --dir constellation --size 40

任意矩形缩放：

  python png_data.py --dir constellation --width 40 --height 40
"""

import argparse
import os
import sys
import tempfile
from typing import Optional, Tuple

from PIL import Image

# 添加Image_Converter路径（向上查找 scripts/Image_Converter）
script_dir = os.path.dirname(os.path.abspath(__file__))
image_converter_path = None
current_dir = script_dir
while True:
    candidate = os.path.join(current_dir, 'scripts', 'Image_Converter')
    if os.path.isdir(candidate):
        image_converter_path = candidate
        break
    parent = os.path.dirname(current_dir)
    if parent == current_dir:
        break
    current_dir = parent

if image_converter_path:
    sys.path.insert(0, image_converter_path)


def _lanczos_resample():
    try:
        return Image.Resampling.LANCZOS  # Pillow >= 9.1
    except AttributeError:
        return Image.LANCZOS


def _png_has_alpha(pil_img: Image.Image) -> bool:
    return pil_img.mode in ('RGBA', 'LA') or (pil_img.mode == 'P' and 'transparency' in pil_img.info)


def _prepare_png_for_lvgl(png_path: str, resize_wh: Optional[Tuple[int, int]]) -> Tuple[str, Optional[str]]:
    """
    Returns (path_to_pass_to_lvgl, temp_path_to_delete_or_none).
    """
    if not resize_wh:
        return png_path, None

    w, h = resize_wh
    if w <= 0 or h <= 0:
        raise ValueError('resize width/height must be positive')

    with Image.open(png_path) as im0:
        im = im0
        if im.mode == 'P' and _png_has_alpha(im):
            im = im.convert('RGBA')
        elif im.mode not in ('RGB', 'RGBA'):
            im = im.convert('RGBA')
        elif im.mode == 'RGB':
            im = im.convert('RGBA')
        im = im.resize((w, h), _lanczos_resample())
        fd, tmp = tempfile.mkstemp(suffix='.png', prefix='lvgl_png_')
        os.close(fd)
        im.save(tmp, 'PNG')
    return tmp, tmp


def png_to_c_array(png_path: str, output_path: str, resize_wh: Optional[Tuple[int, int]] = None) -> bool:
    """转换指定 PNG 为 C 数组；可选先缩放到固定像素再交给 LVGL 转换器。"""
    try:
        from LVGLImage import LVGLImage, ColorFormat, CompressMethod  # type: ignore
    except ImportError as e:
        print(f"✗ 导入错误: {str(e)}")
        print("请确保已安装所需依赖:")
        print("  pip install pillow pypng lz4")
        return False
    except Exception as e:
        print(f"✗ 转换失败: {str(e)}")
        import traceback
        traceback.print_exc()
        return False

    if not os.path.exists(png_path):
        print(f"错误: 找不到文件 {png_path}")
        return False

    print(f"正在读取 {os.path.basename(png_path)}...")
    if resize_wh:
        print(f"  缩放为 {resize_wh[0]}×{resize_wh[1]} 后再转换...")

    temp_lvgl_input: Optional[str] = None
    try:
        work_path, temp_lvgl_input = _prepare_png_for_lvgl(png_path, resize_wh)

        has_alpha = False
        try:
            with Image.open(work_path) as pil_img:
                has_alpha = _png_has_alpha(pil_img)
        except Exception as e:
            print(f"警告: 无法检测透明度，使用 RGB565 格式: {e}")

        if has_alpha:
            print("检测到透明通道，使用 RGB565A8 格式（支持透明度）...")
            color_format = ColorFormat.RGB565A8
        else:
            print("使用 RGB565 格式（适合 LCD 显示，节省内存）...")
            color_format = ColorFormat.RGB565

        img = LVGLImage().from_png(work_path, color_format)

        print("正在生成C数组文件...")
        img.to_c_array(output_path, compress=CompressMethod.NONE)

        print(f"✓ 成功转换: {os.path.basename(png_path)} -> {os.path.basename(output_path)}")

        if os.path.exists(output_path):
            file_size = os.path.getsize(output_path)
            print(f"  生成的文件大小: {file_size} 字节")

        return True
    finally:
        if temp_lvgl_input and os.path.isfile(temp_lvgl_input):
            try:
                os.remove(temp_lvgl_input)
            except OSError:
                pass


def convert_all_pngs(directory: Optional[str] = None, resize_wh: Optional[Tuple[int, int]] = None) -> bool:
    """自动识别目录中的所有 PNG 文件并转换为 C 数组。"""
    if directory is None:
        directory = os.path.dirname(os.path.abspath(__file__))

    png_files = []
    for entry in os.listdir(directory):
        if entry.lower().endswith('.png'):
            png_files.append(os.path.join(directory, entry))

    if not png_files:
        print(f"在目录 {directory} 中未找到PNG文件")
        return False

    print(f"找到 {len(png_files)} 个PNG文件，开始转换...\n")

    success_count = 0
    for png_path in sorted(png_files):
        output_path = os.path.splitext(png_path)[0] + '.c'
        if png_to_c_array(png_path, output_path, resize_wh):
            success_count += 1
        print()

    print(f"转换完成: {success_count}/{len(png_files)} 个文件成功转换")
    return success_count == len(png_files)


def _resolve_target_dir(arg_dir: Optional[str]) -> str:
    if not arg_dir:
        return script_dir
    if os.path.isabs(arg_dir):
        return arg_dir
    return os.path.normpath(os.path.join(script_dir, arg_dir))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='PNG → LVGL C array (png_data.py)')
    parser.add_argument(
        '--dir',
        default=None,
        help='含 PNG 的目录（默认本脚本所在目录）；相对路径相对于本脚本目录',
    )
    parser.add_argument(
        '--size',
        type=int,
        default=None,
        metavar='N',
        help='转换前缩放为 N×N 正方形（例如运势/星座图标 40）',
    )
    parser.add_argument('--width', type=int, default=None, help='与 --height 联用：转换前缩放的宽度')
    parser.add_argument('--height', type=int, default=None, help='与 --width 联用：转换前缩放的高度')
    args = parser.parse_args()

    resize_wh: Optional[Tuple[int, int]] = None
    if args.size is not None:
        resize_wh = (args.size, args.size)
    elif args.width is not None or args.height is not None:
        if args.width is None or args.height is None:
            print('错误: 使用矩形缩放时请同时指定 --width 与 --height')
            sys.exit(1)
        resize_wh = (args.width, args.height)

    target_dir = _resolve_target_dir(args.dir)

    print('=' * 50)
    print('PNG 转换工具')
    print('=' * 50)
    print()

    if not convert_all_pngs(target_dir, resize_wh):
        print()
        print('=' * 50)
        print('转换失败，请检查错误信息')
        print('=' * 50)
        sys.exit(1)

    print()
    print('=' * 50)
    print('转换完成！')
    print('=' * 50)
    sys.exit(0)
