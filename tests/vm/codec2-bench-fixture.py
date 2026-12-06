#!/usr/bin/env python3
"""codec2-bench-fixture.py OUT [h264|h265|av1] [WIDTHxHEIGHT] [FRAMES]: a moving test picture encoded on the host, written in the codec2 reorder
probe's A264 format ("A264", width u16, height u16, count u32; per access unit: size u32, pts u64 in us, bytes; little endian) for
`bin/apklayer stack libapklayer_codec2.so --bench OUT [component]` (aosp/hals/media/codec2/BenchProbe.h)."""
import struct
import sys
import gi
gi.require_version('Gst', '1.0')
from gi.repository import Gst

out, codec = sys.argv[1], (sys.argv[2] if len(sys.argv) > 2 else 'h264')
width, height = map(int, (sys.argv[3] if len(sys.argv) > 3 else '1920x1080').split('x'))
frames = int(sys.argv[4]) if len(sys.argv) > 4 else 300
enc = {'h264': 'x264enc bframes=2 key-int-max=60 speed-preset=veryfast byte-stream=true ! video/x-h264,stream-format=byte-stream,alignment=au',
       'h265': 'x265enc key-int-max=60 speed-preset=veryfast ! video/x-h265,stream-format=byte-stream,alignment=au',
       'av1': 'svtav1enc ! av1parse ! video/x-av1,stream-format=obu-stream,alignment=tu'}[codec]
Gst.init(None)
pipe = Gst.parse_launch('videotestsrc num-buffers=%d pattern=ball ! video/x-raw,format=I420,width=%d,height=%d,framerate=30/1 ! %s ! '
                        'appsink name=sink sync=false' % (frames, width, height, enc))
sink = pipe.get_by_name('sink')
pipe.set_state(Gst.State.PLAYING)
units = []
while True:
    sample = sink.emit('try-pull-sample', 10 * Gst.SECOND)
    if sample is None: break
    buf = sample.get_buffer()
    units.append((buf.pts // 1000, buf.extract_dup(0, buf.get_size())))
pipe.set_state(Gst.State.NULL)
with open(out, 'wb') as f:
    f.write(b'A264' + struct.pack('<HHI', width, height, len(units)))
    for pts, data in units: f.write(struct.pack('<IQ', len(data), pts) + data)
print('%s: %d units, %d bytes' % (out, len(units), sum(len(d) for _, d in units)))
