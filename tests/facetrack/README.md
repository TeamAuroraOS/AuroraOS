# The head tracker's face finder, on a PC

`run.py` builds `test_facetrack.c` with `src/os/FaceTrack.c` as it is and
runs it:

    py tests/facetrack/run.py                 # the checks
    py tests/facetrack/run.py IMG_0001.bmp    # also: is there a face, and where

It checks:

* `ft_from_yuyv()`: the camera's YUYV and UYVY frames halved to luma, each
  pixel the mean of four, mirrored or not;
* the cascade: on smooth random pictures, the number of stages each of 6,000
  windows passes is the same as a plain evaluator gets by summing every cell
  pixel by pixel (so the integral image, the corners, the LBP code's bit order
  and the leaf choice all agree), and some windows get past the first stage;
* `ft_position_256()`: a centred face gives the centre, the edges give the
  centre plus or minus half the gain (QTM's x runs -0.5..0.5; wrapped round
  twelve), reverse mirrors it, every result is in range, and four pixels from
  the middle is about one position.

Pictures given after it are looked at the way the core looks at the camera's
frames (cut to 4:3 and halved to 160 x 120 grey; needs Pillow for anything
but PGM). A photo from the Camera app's front camera is the right kind of
picture. On the PC, with OpenCV's own detector as the reference, the face in
the usual test portrait was found at the same place (centres a pixel apart).

The face model is KU Leuven's (Puttemans, Ergun and Goedemé, VISAPP 2017),
which OpenCV ships, under the BSD licence copied into
`include/face_cascade.h`; `tools/lbpcascade2c.py` made that header from the
model's XML.
