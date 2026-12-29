"""Read a bounded range of integer PCM. Never pass a file name to the tracker."""
from array import array
from pathlib import Path
import re
import struct

from host.fixtures.tones import RATE
from .bench import Refused

INCOMPLETE = "WAV 结构不完整或不一致，请核对本机文件"
UNSUPPORTED = "请使用 16 kHz、16 或 24 位、单声道或双声道的整数 PCM WAV"


def _read(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise Refused(INCOMPLETE)
    return data


def _format(data):
    tag, channels, rate, speed, align, bits = struct.unpack_from("<HHIIHH", data)
    if rate != RATE:
        raise Refused("跟踪器只接受 16 kHz。其他采样率可在 tools/hum.html 核对频谱和支持的格式")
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
    return channels, bits, align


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
            channels, bits, align = _format(_read(stream, length))
        elif name == b"data":
            if not channels or offset is not None or length % align:
                raise Refused(INCOMPLETE)
            offset, frames = stream.tell(), length // align
        stream.seek(end)
    if offset is None:
        raise Refused(INCOMPLETE)
    return offset, frames, channels, bits


def read_clip(filename, channel, start):
    stamp = re.fullmatch(r"([0-9]{1,6})(?:\.([0-9]))?", "0" if start is None else start)
    if not stamp:
        raise Refused("起点用非负秒数，最多一位小数")
    first = int(stamp[1])*RATE + int(stamp[2] or 0)*(RATE//10)
    path = Path(filename)
    if path.drive.startswith("\\\\") or not path.is_file():
        raise Refused("请选择本地 WAV 文件")
    with path.open("rb", buffering=0) as stream:
        offset, frames, channels, bits = _header(stream)
        if channels == 1 and channel:
            raise Refused("单声道文件请省略 --channel")
        channel = "mono" if channels == 1 else channel or "left"
        # 0.2 s fits both whole 128-frame blocks and complete 100 ms reports.
        unit = RATE // 5
        count = min(frames - first, 60*RATE) // unit * unit
        if count < 6*RATE:
            raise Refused("从所选起点起至少需要 6 秒")
        width = bits // 8
        stride = channels * width
        stream.seek(offset + first * stride)
        data = _read(stream, count * stride)
    scale = 1 << (bits-1)
    signal = array("f")
    for i in range(width if channel == "right" else 0, len(data), stride):
        code = int.from_bytes(data[i:i+width], "little", signed=True)
        if code == -scale or code == scale - 1:
            raise Refused("所选声道与时段有满量程样点，可能削波，整段不作判断")
        signal.append(code / scale)
    selection = dict(channel=channel, bits=bits, start_s=first / RATE,
                     duration_s=count / RATE, tail_frames=frames-first-count)
    return selection, signal
