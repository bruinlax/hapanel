/* The ESP-SR models selected in sdkconfig (WakeNet9 "Jarvis"), packed by esp-sr's movemodel.py (CMakeLists.txt) and
   linked into the app image, so an update carries them and no model partition is needed. */
    .section .rodata.srmodels
    .balign 64
    .global srmodels_bin_start
srmodels_bin_start:
    .incbin SRMODELS_BIN
    .global srmodels_bin_end
srmodels_bin_end:
