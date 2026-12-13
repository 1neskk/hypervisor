#!/usr/bin/env python3
"""Tail the hypervisor's RAM log ring over PCIe DMA (PCILeech + LeechCore).

The ring's layout is in src/log/hvlog.h. hvboot reserves it, at physical 8 GiB
when it can, and prints its address on screen. This runs on the second
machine, and needs nothing from the target, so it still works after the target hangs.

    pip install leechcorepyc
    python3 tools/hvlog_tail.py                 # follow this boot, like tail -f
    python3 tools/hvlog_tail.py --once          # print this boot's log and exit
    python3 tools/hvlog_tail.py --prev --once   # include the previous run's text
    python3 tools/hvlog_tail.py --pa 0x7a3b2000 --out hv.log
    python3 tools/hvlog_tail.py --nmi           # make a hung kernel log where it is

On Linux, LeechCore needs access to the FT601 USB device: run as root or add
a udev rule for it.
"""
import argparse
import struct
import sys
import time

import leechcorepyc

MAGIC = b"HVLOGv2\0"
# magic, data_size, reserved, head, boot_id, boot_start
HDR = struct.Struct("<8sIIQQQ")
DATA_OFF = 0x1000
PAGE = 0x1000

LC_MAXADDR = 0x000000FFFFFFF000

# --nmi sends the target an NMI as a message signalled interrupt: a DWORD
# write of the message data to the message address, which the root complex
# delivers to a local APIC instead of to memory (SDM Vol. 3A, "Message
# Address Register Format", "Message Data Register Format"). Interrupt
# remapping (VT-d) must be off for this compatibility format to get through.
# The kernel's NMI handler then prints its exception report (RIP and the
# registers) to serial, and so to the ring, and halts. Before the kernel
# has loaded its IDT, the firmware's own handler takes the NMI instead: it
# writes nothing to the ring and may stop the boot.
MSI_ADDRESS = 0xFEE00000          # bits 31:20 are 0FEEH
MSI_DEST_SHIFT = 12               # destination APIC ID, bits 19:12
MSI_DATA_NMI = 0b100 << 8         # delivery mode NMI; vector ignored, edge

def stamp():
    return time.strftime("%H:%M:%S")

class Ring:
    def __init__(self, lc, pa):
        self.lc = lc
        self.pa = pa
        self.why = None

    def read(self, pa, n):
        start = pa & ~(PAGE - 1)
        end = (pa + n + PAGE - 1) & ~(PAGE - 1)
        return self.lc.read(start, end - start)[pa - start:pa - start + n]

    def header(self):
        """(data_size, head, boot_id, boot_start), or None if no ring is there;
        self.why then says what was found instead."""
        try:
            raw = self.read(self.pa, HDR.size)
        except Exception as e:  # target off, rebooting, link down, DMA blocked
            self.why = f"read failed: {e}"
            return None
        magic, size, _, head, boot_id, boot_start = HDR.unpack(raw)
        if magic != MAGIC:
            self.why = f"no magic, memory there starts {raw[:16].hex(' ')}"
            return None
        if size == 0 or size & (size - 1) or boot_start > head:
            self.why = (f"bad header: data_size {size:#x}, head {head:#x}, "
                        f"boot_start {boot_start:#x}")
            return None
        return size, head, boot_id, boot_start

    def read_stream(self, size, start, end):
        off = start & (size - 1)
        n = end - start
        first = min(n, size - off)
        out = self.read(self.pa + DATA_OFF + off, first)
        if n > first:
            out += self.read(self.pa + DATA_OFF, n - first)
        return out


class Sink:
    def __init__(self, path):
        self.f = open(path, "ab") if path else None

    def emit(self, data):
        if isinstance(data, str):
            data = data.encode()
        sys.stdout.write(data.decode("utf-8", errors="replace"))
        sys.stdout.flush()
        if self.f:
            self.f.write(data)
            self.f.flush()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--pa", type=lambda s: int(s, 0), default=0x200000000,
                    help="physical address of the ring (default 0x200000000)")
    ap.add_argument("--device", default="fpga", help="LeechCore device string")
    ap.add_argument("--interval", type=float, default=0.05,
                    help="poll interval in seconds")
    ap.add_argument("--once", action="store_true",
                    help="print the ring's current contents and exit")
    ap.add_argument("--prev", action="store_true",
                    help="also print what is left of the previous run's log")
    ap.add_argument("--out", help="also append raw output to this file")
    ap.add_argument("--nmi", nargs="?", const=0, type=lambda s: int(s, 0),
                    metavar="APIC_ID",
                    help="first send an NMI to the processor with this APIC ID "
                         "(default 0, the boot processor); the kernel logs "
                         "where it was and halts")
    args = ap.parse_args()

    if args.pa + DATA_OFF > LC_MAXADDR:
        sys.exit(f"--pa {args.pa:#x} is above what LeechCore can read")

    lc = leechcorepyc.LeechCore(args.device, maxaddr=LC_MAXADDR)
    ring = Ring(lc, args.pa)
    sink = Sink(args.out)

    if args.nmi is not None:
        try:
            lc.write(MSI_ADDRESS | (args.nmi << MSI_DEST_SHIFT),
                     struct.pack("<I", MSI_DATA_NMI))
            sink.emit(f"[hvlog_tail {stamp()}: NMI sent to APIC ID {args.nmi}]\n")
        except Exception as e:
            sink.emit(f"[hvlog_tail {stamp()}: NMI not sent: {e}]\n")
        time.sleep(0.5)  # let the handler finish its report
    boot_id = None
    last = 0
    trim = False  # drop a partial first line after the ring has wrapped
    waiting_why = None  # reason last reported while waiting

    try:
        while True:
            hdr = ring.header()
            if hdr is None:
                if args.once:
                    sys.exit(f"no hvlog ring at {args.pa:#x}: {ring.why}")
                if ring.why != waiting_why:
                    sink.emit(f"[hvlog_tail {stamp()}: waiting for a ring at "
                              f"{args.pa:#x}: {ring.why}]\n")
                    waiting_why = ring.why
                time.sleep(0.5)
                continue
            if waiting_why is not None and boot_id is not None:
                sink.emit(f"[hvlog_tail {stamp()}: ring readable again]\n")
            waiting_why = None
            size, head, bid, boot_start = hdr

            if bid != boot_id:
                oldest = max(0, head - size)  # older bytes are overwritten
                if boot_id is not None and boot_start > max(last, oldest):
                    # The last boot went on writing after our last read, while
                    # the target could not be read (DMA cut off, or reset).
                    # A kept ring still holds that text, just before this
                    # boot's: often the most telling part.
                    sink.emit(f"\n=== hvlog: end of boot_id {boot_id:#x}, "
                              f"not seen live ===\n")
                    sink.emit(ring.read_stream(size, max(last, oldest), boot_start))
                elif boot_id is None and args.prev and boot_start > oldest:
                    sink.emit("\n=== hvlog: previous run (what is left of it) ===\n")
                    sink.emit(ring.read_stream(size, oldest, boot_start))
                boot_id = bid
                last = max(boot_start, oldest)
                trim = last > boot_start
                sink.emit(f"\n=== hvlog boot_id {bid:#x}, ring {size} bytes, "
                          f"seen {stamp()} ===\n")
            if head < last:  # shouldn't happen within one boot
                last = head
            if head - last > size:
                sink.emit(f"\n[hvlog_tail: lost {head - size - last} bytes]\n")
                last = head - size
                trim = True

            if head > last:
                data = ring.read_stream(size, last, head)
                # If the writer lapped us while we were reading, the oldest
                # part of `data` may already be overwritten: check and retry.
                again = ring.header()
                if again and again[2] == bid and again[1] - last > size:
                    continue
                last = head
                if trim:
                    nl = data.find(b"\n")
                    if nl < 0:
                        continue  # still inside the partial line
                    data = data[nl + 1:]
                    trim = False
                sink.emit(data)

            if args.once:
                break
            time.sleep(args.interval)
    except KeyboardInterrupt:
        pass
    finally:
        lc.close()


if __name__ == "__main__":
    main()
