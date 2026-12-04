# Extend UIFlow's CoreS3 manifest so its required startup modules, including
# _boot.py and the board startup package, remain frozen into the image.
include("$(MPY_DIR)/../m5stack/boards/manifest.py")
freeze_as_mpy("$(MPY_DIR)/../m5stack/coffee-frozen")
