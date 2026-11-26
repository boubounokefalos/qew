#!/bin/sh
# art/ICON1.PMF, the XMB's animated icon: tools/make_art.py --frames draws the loop
# into build/icon1/, x264 encodes it the way the PMFs that play in the XMB are
# (Main 2.1, CABAC, no B-frames, one reference frame, an IDR every 59 pictures, HRD
# and pic_struct SEI, an access unit delimiter per picture), and tools/make_pmf.py
# (from XLT) lays the stream out as a PSMF file.
set -e
cd "$(dirname "$0")/.."
python3 -I tools/make_art.py --frames
ffmpeg -v error -y -framerate 30000/1001 -i build/icon1/%03d.png \
    -vf "scale=out_range=full,format=yuvj420p" \
    -c:v libx264 -profile:v main -level:v 2.1 -preset veryslow -b:v 450k -maxrate 900k -bufsize 900k \
    -bf 0 -refs 1 -g 59 -keyint_min 59 -sc_threshold 0 -weightp 0 -coder cabac \
    -x264-params "aud=1:nal-hrd=vbr:pic-struct=1:force-cfr=1" -color_range pc -f h264 build/icon1.h264
python3 -I tools/make_pmf.py build/icon1.h264 art/ICON1.PMF
echo art/ICON1.PMF
