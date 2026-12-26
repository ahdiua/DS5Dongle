"""测量 Windows 应用能观察到的 XInput 状态变化间隔和采样循环间隔。"""

import argparse
from collections import Counter
import ctypes
import math
import sys
from time import perf_counter_ns


class XInputState(ctypes.Structure):
    # XINPUT_STATE contains a DWORD and a 12-byte XINPUT_GAMEPAD. Only the
    # packet number is read. The API overwrites the same scratch buffer.
    _fields_ = [("dwPacketNumber", ctypes.c_uint32), ("_gamepad", ctypes.c_ubyte * 12)]


def xinput_reader():
    if sys.platform != "win32":
        raise RuntimeError("需要在 Windows 上运行此工具。")
    try:
        # LOAD_LIBRARY_SEARCH_SYSTEM32 avoids loading a game's local XInput shim.
        get_state = ctypes.WinDLL("xinput1_4.dll", winmode=0x800).XInputGetState
    except OSError as exc:
        raise RuntimeError(f"无法加载系统 XInput 1.4 库。{exc}") from exc
    get_state.argtypes = [ctypes.c_uint32, ctypes.POINTER(XInputState)]
    get_state.restype = ctypes.c_uint32
    state = XInputState()
    pointer = ctypes.byref(state)

    def read_packet(slot):
        result = get_state(slot, pointer)
        if result == 1167:  # ERROR_DEVICE_NOT_CONNECTED
            return None
        if result:
            raise RuntimeError(f"读取 XInput 槽位 {slot} 失败，Windows 错误码为 {result}。")
        return state.dwPacketNumber

    return read_packet


def select_slot(read_packet, slot):
    for index in range(4) if slot is None else (slot,):
        if read_packet(index) is not None:
            return index
    where = "" if slot is None else f"在槽位 {slot} "
    raise RuntimeError(f"{where}未找到 XInput 手柄。请先连接手柄并切换到 XInput 模式。")


def measure(read_packet, slot, duration_ns, clock=perf_counter_ns):
    # Histograms keep timing counts only, even when the loop runs millions
    # of times. Measure at API return, including any scheduler delays.
    changes, gaps = Counter(), Counter()
    last_change = None
    previous = read_packet(slot)
    if previous is None:
        raise RuntimeError(f"槽位 {slot} 的手柄已断开，请重新连接后重试。")
    start = now = clock()
    while now - start < duration_ns:
        packet = read_packet(slot)
        sampled = clock()
        if packet is None:
            raise RuntimeError(f"槽位 {slot} 的手柄在采样期间断开，请重新连接后重试。")
        gaps[sampled - now] += 1
        now = sampled
        if packet != previous:
            # A jump or wrap is one observation. Do not infer timestamps for
            # states the application never saw, or count startup as a change.
            if last_change is not None:
                changes[now - last_change] += 1
            last_change = now
            previous = packet
    return changes, gaps


def percentiles(histogram):
    """Return nearest-rank P50, P95, P99 and maximum in nanoseconds."""
    count = sum(histogram.values())
    if not count:
        return None
    ranks = [(count * p + 99) // 100 for p in (50, 95, 99, 100)]
    values = []
    seen = 0
    for interval, frequency in sorted(histogram.items()):
        seen += frequency
        while len(values) < len(ranks) and seen >= ranks[len(values)]:
            values.append(interval)
    return tuple(values)


def report(name, histogram):
    values = percentiles(histogram)
    if values is None:
        print(f"{name}样本不足。请在采样期间持续转动摇杆，或延长时长。")
        return
    fields = "  ".join(f"{label}={ns / 1_000_000:.4f}"
                       for label, ns in zip(("P50", "P95", "P99", "max"), values))
    print(f"{name} (ms)  n={sum(histogram.values())}  {fields}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--slot", type=int, choices=range(4), help="手柄槽位，默认使用首个已连接的槽位")
    parser.add_argument("--duration", type=float, default=10, help="采样时长，单位为秒，默认 10")
    args = parser.parse_args(argv)
    duration_ns = args.duration * 1_000_000_000
    if not math.isfinite(duration_ns) or duration_ns < 1:
        parser.error("--duration 必须是有效的正数，最短为 1 纳秒")
    try:
        read_packet = xinput_reader()
        slot = select_slot(read_packet, args.slot)
        print("仅统计应用观察到的状态变化和采样空档，不测 USB 轮询率或端到端延迟。")
        print(f"正在采样槽位 {slot}，请持续转动摇杆 {args.duration:g} 秒。", flush=True)
        changes, gaps = measure(read_packet, slot, int(duration_ns))
    except RuntimeError as exc:
        print(exc, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("采样已取消。", file=sys.stderr)
        return 130
    report("状态变化间隔", changes)
    report("本地采样间隔", gaps)
    return 0


if __name__ == "__main__":
    sys.exit(main())
