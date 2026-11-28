# Screen preview on a PC

Renders KickVita's real screen code (`src/views.c`, `src/gfx.c`, `src/watch.c`) into PNG files with sample
channels, using a small software stand-in for vita2d and the player (`fake.c`). Handy for checking layouts
without a Vita.

```sh
cd tests/preview
python3 make_font.py
mkdir -p out
cc -w -D__vita__ -I../../src -I../../third_party/vitaiptv -I../../third_party/stb -idirafter $VITASDK/arm-vita-eabi/include \
   fake.c preview.c ../../src/views.c ../../src/gfx.c ../../src/watch.c -lm -lpthread -o preview
./preview   # -> out/*.ppm (convert with any image tool)
```
