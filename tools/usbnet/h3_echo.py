"""Hardware test H3 (docs/driver-layer/h3-echo.md): round trips to a Wii's
AX88179 driven by SlippWii's own driver (config.ini: test_usb_scan=3).

Sends a numbered test frame 60 times a second (broadcast, Ethernet type
0x88b5, "SLPWII H3 "), captures the Wii's answers ("SLPWII H3R", the bulk-in
setting's letter in byte 28), and prints the round-trip times per setting.
Both directions' times come from the same capture clock (Npcap's) when Npcap
captures the frames this script sends; if it doesn't, the send times are the
system clock's at sending (the report says which).

Needs Npcap (Wireshark installs it) and scapy:
    python -m pip install scapy
Start it before the Wii boots; it stops 10 s after the last answer.
    python tools/usbnet/h3_echo.py --list
    python tools/usbnet/h3_echo.py [--iface NAME_OR_INDEX] [--seconds 240]
"""
import argparse
import statistics
import struct
import sys
import time

ETHERTYPE = 0x88B5
FRAME_LEN = 155
RATE_HZ = 60


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--list', action='store_true', help='list network interfaces and exit')
    ap.add_argument('--iface', help="the interface wired to the Wii's network: its Index or Name from --list "
                    "(default: scapy's default)")
    ap.add_argument('--seconds', type=float, default=240, help='longest run (default 240)')
    args = ap.parse_args()
    try:
        from scapy.all import AsyncSniffer, Ether, conf, get_if_hwaddr
    except ImportError:
        sys.exit('scapy is missing: python -m pip install scapy')
    if args.list:
        conf.ifaces.show()
        return
    if args.iface and args.iface.isdigit():
        iface = conf.ifaces.dev_from_index(int(args.iface))
    else:
        iface = conf.ifaces.dev_from_name(args.iface) if args.iface else conf.iface
    mine = get_if_hwaddr(iface).lower()
    print(f'interface: index {getattr(iface, "index", "?")}, {getattr(iface, "description", "") or iface} '
          f'(its MAC starts {mine[:8]})')
    answers = [0]

    def seen_one(p):
        if bytes(p)[14:24] == b'SLPWII H3R':
            answers[0] += 1

    sniffer = AsyncSniffer(iface=iface, filter=f'ether proto 0x{ETHERTYPE:04x}', store=True, prn=seen_one)
    sniffer.start()
    time.sleep(1)
    sock = conf.L2socket(iface=iface)
    sent_at = {}
    seq = 0
    start = time.perf_counter()
    next_t = start
    last_reply = None
    seen = 0
    print('sending 60 frames a second; boot the Wii now (Ctrl+C stops)')
    try:
        while time.perf_counter() - start < args.seconds:
            payload = b'SLPWII H3 ' + struct.pack('>I', seq)
            frame = Ether(dst='ff:ff:ff:ff:ff:ff', src=mine, type=ETHERTYPE) / payload.ljust(FRAME_LEN - 14, b'\0')
            sent_at[seq] = time.time()
            sock.send(frame)
            seq += 1
            if seq % RATE_HZ == 0:
                got = answers[0]
                if got != seen:
                    seen, last_reply = got, time.perf_counter()
                    print(f'  {seq} sent, {got} answers', flush=True)
                elif last_reply and time.perf_counter() - last_reply > 10:
                    print('no answer for 10 s: done')
                    break
            next_t += 1 / RATE_HZ
            while time.perf_counter() < next_t:
                pass
    except KeyboardInterrupt:
        print('stopped')
    sock.close()
    time.sleep(0.5)
    packets = sniffer.stop()
    report(packets, mine, seq, sent_at)


def report(packets, mine, sent, sent_at):
    out, back = {}, {}
    for p in packets:
        b = bytes(p)
        if len(b) < 30 or b[12:14] != struct.pack('>H', ETHERTYPE):
            continue
        n = struct.unpack('>I', b[24:28])[0]
        if b[14:24] == b'SLPWII H3 ' and b[6:12].hex(':') == mine:
            out.setdefault(n, float(p.time))
        elif b[14:24] == b'SLPWII H3R' and b[0:6].hex(':') == mine:
            back.setdefault(n, (float(p.time), chr(b[28]), b[29]))
    print(f'\n{sent} sent, {len(out)} of them captured going out, {len(back)} answers')
    if not out:
        print('(Npcap did not capture our own frames: send times are the system clock at sending)')
        out = sent_at
    if not back:
        print('No answers. Is test_usb_scan=3 in config.ini, the cable in, and this the right interface (--list)?')
        return
    by = {}
    for n, (t, v, nf) in back.items():
        if n in out:
            by.setdefault(v, []).append(((t - out[n]) * 1e6, nf))
    print('setting  answers  round trip in us: min    median   p90      p99      max     (frames per transfer > 1)')
    for v in sorted(by):
        rtt = sorted(r for r, _ in by[v])
        multi = sum(1 for _, nf in by[v] if nf > 1)
        q = lambda f: rtt[min(len(rtt) - 1, int(f * len(rtt)))]
        print(f'   {v}     {len(rtt):6d}            {rtt[0]:7.0f}  {statistics.median(rtt):7.0f}  {q(0.9):7.0f}  '
              f'{q(0.99):7.0f}  {rtt[-1]:7.0f}   ({multi})')
    print('\nCopy everything from "sent" down into your reply.')


if __name__ == '__main__':
    main()
