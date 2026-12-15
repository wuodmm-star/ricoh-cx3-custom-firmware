/* yunet_frame.h - camera frame -> YuNet input (downscale + 90-degree rotation) and the inverse
 * mapping of the detected boxes.  Integer only, no libc; bit-exact with frame.py.
 *
 * frame: the camera's 8-bit grey detector frame (320x240).  lw = landscape input width:
 *   160 -> factor 2   (2x2 box average)               landscape 160x120, portrait 120x160
 *   128 -> factor 2.5 (area weights 2,2,1 / 1,2,2)    landscape 128x96,  portrait 96x128
 * rot: 0 = none, 1 = rotate the image 90 degrees clockwise, 2 = 180, 3 = 90 degrees anticlockwise.
 * For the camera's orientation codes (1 landscape, 2 and 3 portrait) the rotation that makes faces
 * upright is a parameter: yunet_rot_for_orientation(code, rot_for_code2, rot_for_code3).
 */
#ifndef YUNET_FRAME_H
#define YUNET_FRAME_H
#include "yunet.h"

int  yunet_rot_for_orientation(int code, int rot_for_code2, int rot_for_code3);
/* writes the detector input (pitch = *dw) into dst (lw*lh bytes); returns 0 or <0 if unsupported */
int  yunet_frame_input(const yk_u8 *frame, int fw, int fh, int fpitch, int lw, int rot,
                       yk_u8 *dst, int *dw, int *dh);
/* boxes from yunet_result() (1/16 px of the detector input) -> 1/16 px of the unrotated frame */
void yunet_faces_to_frame(yunet_face *f, int n, int rot, int lw, int lh, int fw);

#endif
