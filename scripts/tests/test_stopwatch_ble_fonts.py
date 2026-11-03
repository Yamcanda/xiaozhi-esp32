"""Coverage and reproducibility tests for the Stopwatch BLE Remote fonts."""
import json
import re
import runpy
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GENERATOR = ROOT / "scripts/generate_stopwatch_weather_fonts.py"
OUTPUT = ROOT / "main/boards/m5stack/stopwatch/stopwatch_weather_fonts.c"
COMPONENT = ROOT / "managed_components/78__xiaozhi-fonts"

# Fixed BLE UI copy, grouped by actual label font size, including all state and
# action notices. Keep this independent of the generator's vocabulary.
BLE_20 = (
    "启动中...", "媒体", "滑动", "音量", "触觉反馈: 关", "触觉反馈: 开",
    "A/B: 上/下  中: 点击  双击B: 切换",
    "A/B: 上一/下一  双击B: 切换", "在主机蓝牙设置中配对", "配对",
    "长按A+B: 返回主页", "清除所有配对", "返回", "离开页面后蓝牙可能保持连接",
    "清除所有蓝牙配对?", "重启后清除所有蓝牙\n配对及隐私数据\n所有主机需重新配对",
    "确认", "取消", "准备中...", "请重启设备以清除", "重启后已清除记录",
    "清除失败，请重启", "正在准备清除", "请在设置中清除配对记录", "当前系统无法清除配对",
    "启动失败，请点重试", "断开", "重启", "重试", "不可用", "已停止",
    "启动遥控后配对", "配对开放中(60秒)", "等待已配对主机",
    "在蓝牙设置中选择\nStopwatch Remote", "已连接，未就绪", "等待主机就绪", "已连接",
    "出错，请点重试", "点重试以重新启动", "出错，请重启设备", "请重启设备",
    "已请求断开", "忙，请重试", "请先重启设备", "已请求配对", "已请求启动，请再点配对",
    "启动失败，请重试", "请先连接主机", "发送失败，请重试", "重复配对被拒绝",
)
BLE_30 = ("连接设备", "配对开放中", "连接中", "连接出错", "设备设置")


def generated_cmap(source, size):
    """Decode the emitted sparse cmap, rather than trusting the input charset."""
    prefix = f"weather_{size}"
    unicode_block = re.search(
        rf"static const uint16_t {prefix}_unicode\[\] = \{{(.*?)\n\}};", source, re.S
    ).group(1)
    offsets = [int(value, 16) for value in re.findall(r"0x([0-9a-f]+)", unicode_block)]
    cmap = re.search(
        rf"static const lv_font_fmt_txt_cmap_t {prefix}_cmaps\[\] = \{{\{{(.*?)\n\}}\}};",
        source, re.S,
    ).group(1)
    start = int(re.search(r"\.range_start = (0x[0-9a-f]+)", cmap).group(1), 16)
    length = int(re.search(r"\.range_length = (\d+)", cmap).group(1))
    count = int(re.search(r"\.list_length = (\d+)", cmap).group(1))
    assert count == len(offsets) and offsets == sorted(set(offsets))
    assert offsets and offsets[-1] < length
    assert ".glyph_id_start = 1" in cmap and "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY" in cmap
    return {start + offset for offset in offsets}


def basic_cmap(size):
    """Decode the actual linked fallback's continuous and sparse cmaps."""
    source = (COMPONENT / f"src/font_noto_sans_basic_{size}_4.c").read_text(encoding="utf-8")
    arrays = {
        name: [int(value, 16) for value in re.findall(r"0x([0-9a-fA-F]+)", body)]
        for name, body in re.findall(
            r"static const uint16_t (unicode_list_\d+)\[\] = \{(.*?)\};", source, re.S
        )
    }
    cmaps = re.findall(
        r"\.range_start = (\d+),\s*\.range_length = (\d+),\s*\.glyph_id_start = (\d+),"
        r"\s*\.unicode_list = (\w+),\s*\.glyph_id_ofs_list = NULL,\s*\.list_length = (\d+),"
        r"\s*\.type = LV_FONT_FMT_TXT_CMAP_(FORMAT0_TINY|SPARSE_TINY)", source,
    )
    codepoints = set()
    for start, length, first, array, count, kind in cmaps:
        start, length, first, count = map(int, (start, length, first, count))
        assert first > 0
        offsets = range(length) if kind == "FORMAT0_TINY" else arrays[array]
        assert kind == "FORMAT0_TINY" or len(offsets) == count
        assert all(offset < length for offset in offsets)
        codepoints.update(start + offset for offset in offsets)
    return codepoints


class StopwatchBleFontsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = OUTPUT.read_text(encoding="utf-8")
        cls.generator = runpy.run_path(str(GENERATOR))

    def test_generator_reproducible(self):
        result = subprocess.run([sys.executable, str(GENERATOR), "--check"],
                                capture_output=True, text=True, encoding="utf-8", timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_ble_copy_fixture_tracks_ui_literals(self):
        ui = (ROOT / "main/boards/m5stack/stopwatch/stopwatch_ble_remote_ui.cc").read_text(encoding="utf-8")
        strings = re.findall(r'BLE_TEXT\(\s*((?:"(?:\\.|[^"\\])*"\s*)+)\s*,\s*("(?:\\.|[^"\\])*")\s*\)', ui)
        ui_copy = {json.loads(chinese) for _, chinese in strings}
        self.assertEqual(ui_copy, set(BLE_20 + BLE_30))
        self.assertIn("kFont20 = &font_stopwatch_weather_20", ui)
        self.assertIn("kFont30 = &font_stopwatch_weather_30", ui)

    def test_exact_ble_chinese_glyphs_exist_in_each_generated_cmap(self):
        for size, strings in ((20, BLE_20), (30, BLE_30)):
            with self.subTest(size=size):
                needed = {ord(c) for text in strings for c in text if "一" <= c <= "鿿"}
                cmap = generated_cmap(self.source, size)
                self.assertFalse(needed - cmap,
                                 f"missing {size}px Chinese glyphs: {''.join(map(chr, sorted(needed - cmap)))}")
                # Every sparse-cmap entry must have the matching ordered glyph descriptor.
                glyph_block = re.search(
                    rf"static const lv_font_fmt_txt_glyph_dsc_t weather_{size}_glyphs\[\] = \{{(.*?)\n\}};",
                    self.source, re.S,
                ).group(1)
                descriptors = [int(cp, 16) for cp in re.findall(r"\}, /\* U\+([0-9A-F]+) ", glyph_block)]
                self.assertEqual(descriptors, sorted(cmap))

    def test_ascii_fallback_and_punctuation_at_both_sizes(self):
        basic_metadata = set(json.loads((COMPONENT / "charsets/basic.json").read_text(encoding="utf-8"))["codepoints"])
        ascii_printable = set(range(0x20, 0x7f))
        for size, strings in ((20, BLE_20), (30, BLE_30)):
            with self.subTest(size=size):
                fallback = basic_cmap(size)
                self.assertTrue(ascii_printable <= fallback)
                font = re.search(rf"const lv_font_t font_stopwatch_weather_{size} = \{{(.*?)\n\}};",
                                 self.source, re.S).group(1)
                self.assertIn(f".fallback = &font_noto_sans_basic_{size}_4", font)
                # Newlines are LVGL controls, not glyphs. Non-ASCII punctuation
                # is resolved using the actual fallback cmap at this size.
                needed = {ord(c) for text in strings for c in text if c != "\n"}
                self.assertFalse(needed - generated_cmap(self.source, size) - fallback)
                self.assertTrue(needed - generated_cmap(self.source, size) <= basic_metadata)

    def test_license_and_source_provenance_are_preserved(self):
        license_text = OUTPUT.with_suffix(".LICENSE.txt").read_text(encoding="utf-8")
        self.assertIn("SIL OPEN FONT LICENSE Version 1.1", license_text)
        self.assertIn("Copyright 2014-2021 Adobe", license_text)
        self.assertIn("Licensed under SIL OFL 1.1", self.source)
        for size in (16, 20, 30):
            self.assertIn(f"font_noto_sans_common_{size}_4.bin SHA-256:", self.source)


if __name__ == "__main__":
    unittest.main()
