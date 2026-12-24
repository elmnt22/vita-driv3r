# FFmpeg 7.1 as used by the port

Source: https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz, unchanged. Only the Bink demuxer and decoders are built.

```
./configure --prefix=<where to> --enable-cross-compile --target-os=none --arch=arm --cpu=cortex-a9 \
  --cross-prefix=arm-vita-eabi- --host-cc=arm-vita-eabi-gcc \
  --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network \
  --disable-avdevice --disable-avfilter --disable-swscale \
  --disable-pthreads --disable-w32threads --disable-os2threads --disable-runtime-cpudetect --disable-debug \
  --enable-neon --enable-swresample \
  --enable-decoder='bink,binkaudio_rdft,binkaudio_dct' --enable-demuxer=bink \
  --extra-cflags='-O3 -mfpu=neon -mfloat-abi=hard -mtune=cortex-a9 -ffast-math -fno-short-enums'
make && make install
```

No GPL or non-free parts are switched on, so the LGPL 2.1 or later applies.
