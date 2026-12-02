# Link the prebuilt Espressif esp_new_jpeg archive for the current chip.
# The upstream component only ships precompiled .a files (no sources).
Import("env")
import os

proj = env.subst("$PROJECT_DIR")
chip = "esp32s3" if env.subst("$PIOENV") == "s3cam" else "esp32"
libdir = os.path.join(proj, "components", "esp_new_jpeg", "lib", chip)
env.Append(LIBPATH=[libdir])
env.Append(LIBS=["esp_new_jpeg"])