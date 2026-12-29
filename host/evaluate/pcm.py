"""Read a bounded range of integer PCM. Never pass a file name to the tracker."""
from array import array
from pathlib import Path
import re
import struct

from host.fixtures.tones import RATE
from .bench import Refused
from .resample import SOURCE_RATES, context_frames, convert

INCOMPLETE = "WAV 结构不完整或不一致，请核对本机文件"
UNSUPPORTED = "请使用 16 或 24 位、单声道或双声道的整数 PCM WAV"


def _read(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise Refused(INCOMPLETE)
    return data


def _format(data):
    tag, channels, rate, speed, align, bits = struct.unpack_from("<HHIIHH", data)
    if rate != RATE and rate not in SOURCE_RATES:
        raise Refused("支持 16 kHz，或加 --resample 转换 44.1 和 48 kHz。其他格式可查看 tools/hum.html")
    if channels not in (1, 2) or bits not in (16, 24):
        raise Refused(UNSUPPORTED)
    # Match the browser's full-width mono or stereo integer PCM profiles.
    if tag == 0xfffe and len(data) == 40:
        extra, valid, mask, subtype = struct.unpack_from("<HHI16s", data, 16)
        pcm = bytes.fromhex("0100000000001000800000aa00389b71")
        if (extra != 22 or valid != bits or subtype != pcm
                or mask not in (0, 4 if channels == 1 else 3)):
            raise Refused(UNSUPPORTED)
    elif tag != 1 or data[16:] not in (b"", bytes(2)):
        raise Refused(UNSUPPORTED)
    if align != channels * (bits // 8) or speed != rate * align:
        raise Refused(INCOMPLETE)
    return channels, bits, align, rate


def _header(stream):
    size = stream.seek(0, 2)
    stream.seek(0)
    tag, length, kind = struct.unpack("<4sI4s", _read(stream, 12))
    if tag != b"RIFF" or kind != b"WAVE":
        raise Refused(UNSUPPORTED)
    if length + 8 != size:
        raise Refused(INCOMPLETE)
    channels = offset = None
    count = 0
    while stream.tell() < size:
        count += 1
        if count > 128:
            raise Refused("WAV 区块过多，请使用结构简单的 PCM 文件")
        name, length = struct.unpack("<4sI", _read(stream, 8))
        end = stream.tell() + length + length % 2
        if end > size:
            raise Refused(INCOMPLETE)
        if name == b"fmt ":
            if channels is not None or length not in (16, 18, 40):
                raise Refused(UNSUPPORTED)
            channels, bits, align, rate = _format(_read(stream, length))
        elif name == b"data":
            if not channels or offset is not None or length % align:
                raise Refused(INCOMPLETE)
            offset, frames = stream.tell(), length // align
        stream.seek(end)
    if offset is None:
        raise Refused(INCOMPLETE)
    return offset, frames, channels, bits, rate


def _selection(rate, frames, start_tenths, duration_tenths):
    before, after = context_frames(rate)
    if start_tenths is None:
        start_tenths = 1 if before else 0
    first = start_tenths * (rate // 10)
    if first < before:
        raise Refused("转换需起点前的真实样本，请改用 --start 0.1 或更晚的起点")
    # 0.2 s fits both whole 128-frame blocks and complete 100 ms reports.
    available = frames - first - after
    if duration_tenths is not None:
        count = duration_tenths * (rate // 10)
        if count > available:
            margin = f"，转换还需要从终点起 {after} 帧" if after else ""
            raise Refused(f"文件不足以覆盖指定时长{margin}，请核对起点和时长")
        return first, count, before, after
    unit = rate // 5
    count = min(available, 60*rate) // unit * unit
    if count < 6*rate:
        if after:
            raise Refused(f"转换需要从起点起至少 6 秒，另加 {after} 帧。最早可从 0.1 秒开始，请选用足够长的文件")
        raise Refused("从所选起点起至少需要 6 秒")
    return first, count, before, after


def _tenths(text, message):
    if text is None:
        return None
    stamp = re.fullmatch(r"([0-9]{1,6})(?:\.([0-9]))?", text)
    if not stamp:
        raise Refused(message)
    return int(stamp[1])*10 + int(stamp[2] or 0)


def read_clip(filename, channel, start, resample=False, duration=None):
    start_tenths = _tenths(start, "起点用非负秒数，最多一位小数")
    message = "时长须为 6–60 秒，按 0.2 秒递增，最多一位小数"
    duration_tenths = _tenths(duration, message)
    if duration_tenths is not None and (not 60 <= duration_tenths <= 600 or duration_tenths % 2):
        raise Refused(message)
    path = Path(filename)
    if path.drive.startswith("\\\\") or not path.is_file():
        raise Refused("请选择本地 WAV 文件")
    with path.open("rb", buffering=0) as stream:
        offset, frames, channels, bits, rate = _header(stream)
        if rate != RATE and not resample:
            raise Refused("默认只接受 16 kHz。此文件可加 --resample 低通转换，或在 tools/hum.html 按原速查看")
        if channels == 1 and channel:
            raise Refused("单声道文件请省略 --channel")
        channel = "mono" if channels == 1 else channel or "left"
        first, count, before, after = _selection(rate, frames, start_tenths, duration_tenths)
        width = bits // 8
        stride = channels * width
        stream.seek(offset + (first - before) * stride)
        data = _read(stream, (before + count + after) * stride)
    scale = 1 << (bits-1)
    signal = array("f")
    for i in range(width if channel == "right" else 0, len(data), stride):
        code = int.from_bytes(data[i:i+width], "little", signed=True)
        if code == -scale or code == scale - 1:
            area = "所选声道的片段或滤波所需的相邻部分" if before else "所选声道与时段"
            raise Refused(f"{area}有满量程样点，可能削波，整段不作判断")
        signal.append(code / scale)
    selection = dict(channel=channel, bits=bits, start_s=first / rate,
                     duration_s=count / rate, tail_frames=frames-first-count-after)
    if rate != RATE:
        signal = convert(signal, rate)
        selection.update(source_rate_hz=rate, tracker_rate_hz=RATE, stop_s=(first+count) / rate,
                         context_before_frames=before, context_after_frames=after,
                         conversion_note="先低通再转换至 16 kHz。背景与启停波形可能改变，影响确认和撤回时刻。")
    return selection, signal
