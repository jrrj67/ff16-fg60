# MihawkGen (from LPZ-Framegen)

The neural frame generator of [LPZ-Framegen](https://github.com/Lilpez/LPZ-Framegen) (commit 177cc46), by Mihawk, GPL-3.0-or-later
(see `MihawkGen-LICENSE.md`). The GLSL sources, the SPIR-V of the shaders without sources, the pass graph (`pipe.h`) and the
weights (`weights.c`) are copied unchanged.

`gen_mihawk_h.py` turns them into `mihawk_gen.h` and `mihawk_weights.h`; `../mihawk.inc` runs the 40 passes through this
module's Vulkan device in place of LSFG (`G6_MIHAWK=1`, paced loop).

`host_test/harness.cpp` runs `mihawk.inc` on lavapipe with a moving noise texture and compares the generated frame with the
true middle frame: on 24 / 64 / 160 px moves the mean error is 0.004 / 0.004 / 0.008, against 0.048 / 0.070 / 0.093 for a
plain blend of the two frames.
