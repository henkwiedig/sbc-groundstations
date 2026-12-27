#!/usr/bin/env python3
# Loads live4.bin (or live3.bin) into the AIC8800D80 through the driver's debugfs register access and runs it until the
# viewer closes /dev/aiciq. Checks the firmware first: all addresses belong to one firmware build.
import glob, os, re, struct, sys, time
CODE, RES, PAR, MAGIC = 0x171000, 0x174000, 0x174800, 0x174ff0
TBL, ORIG = 0x152984, 0x152519      # handler pointer of the "read memory" debug command = our hook
RXF = 0x40320060                    # receive filter; 0 = no WiFi frames. They land in the capture buffer and kill the firmware
f = os.open(glob.glob('/sys/kernel/debug/ieee80211/*/rwnx/regdbg')[0], os.O_WRONLY)
k = os.open('/dev/kmsg', os.O_RDONLY | os.O_NONBLOCK); os.lseek(k, 0, os.SEEK_END)
def cmd(op, a, v, tag):
    os.write(f, b'%x %x %x\0' % (op, a, v))
    pat = re.compile(tag + rb'\[0x%x\] = \[0x([0-9a-f]+)\]' % a); end, got = time.monotonic() + 2, None
    while time.monotonic() < end:
        try: m = pat.search(os.read(k, 8192))
        except BlockingIOError:
            if got is not None: return got
            time.sleep(0.0005); continue
        except BrokenPipeError: continue
        if m: got = int(m.group(1), 16)
    if got is None: raise SystemExit('no reply for %08x' % a)
    return got
rd = lambda a: cmd(0, a, 0, rb';')
wr = lambda a, v: cmd(1, a, v, rb'after write : ')
blob = open(sys.argv[1], 'rb').read(); blob += b'\0' * (-len(blob) % 4)
W = struct.unpack('<%dI' % (len(blob) // 4), blob)
if rd(0x12001c) != 0x06090101 or rd(TBL - 4) != 0x400 or rd(TBL) != ORIG: raise SystemExit('unknown chip firmware, not touching it')
for i, w in enumerate(W): wr(CODE + 4 * i, w)
if any(rd(CODE + 4 * i) != w for i, w in enumerate(W)): raise SystemExit('chip code did not verify')
old = rd(RXF); wr(RXF, 0); wr(PAR, 0xffffffff); wr(PAR + 4, 0x20000000); wr(TBL, CODE | 1)
if len(sys.argv) > 2 and not os.path.exists('/proc/%s/exe' % sys.argv[2]):  # nobody would end the stream
    wr(TBL, ORIG); wr(RXF, old); raise SystemExit('the viewer has already ended')
print('running', flush=True)
os.write(f, b'0 %x 0\0' % MAGIC)    # returns when the stream has ended
time.sleep(0.3); r = [rd(RES + 4 * i) for i in range(11)]; wr(TBL, ORIG); wr(RXF, old)
print('stopped: %d packets sent, %d dropped (401 belong to the stop), %d late' % (r[2], r[3], r[4]))
