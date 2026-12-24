/*
 * aim_vp8.c - VP8 key frames (RFC 6386), the lossy pictures in WebP.
 *
 * Decoder: segments, all prediction modes, up to eight token partitions, both loop filters; chroma is
 * brought to full size and to RGB the way libwebp does it, so that both make the same pixels.
 *
 * Encoder: one quantizer for the picture, 16 x 16 or 4 x 4 prediction for each macroblock by the
 * least distortion + lambda * bits, costs from the picture's own token statistics (two rounds), and
 * the loop filter level that comes nearest to the original.
 */
#include "aim_internal.h"

/* token probabilities [4 types][8 bands][3 contexts][11]: at first, and that a file changes them */
static const uint8_t COEF_PROB[1056] = {
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 253, 136, 254, 255, 228, 219, 128, 128, 128, 128, 128, 189, 129, 242, 255, 227, 213, 255, 219, 128, 128, 128, 106,
    126, 227, 252, 214, 209, 255, 255, 128, 128, 128, 1, 98, 248, 255, 236, 226, 255, 255, 128, 128, 128, 181, 133, 238, 254, 221, 234, 255, 154,
    128, 128, 128, 78, 134, 202, 247, 198, 180, 255, 219, 128, 128, 128, 1, 185, 249, 255, 243, 255, 128, 128, 128, 128, 128, 184, 150, 247, 255,
    236, 224, 128, 128, 128, 128, 128, 77, 110, 216, 255, 236, 230, 128, 128, 128, 128, 128, 1, 101, 251, 255, 241, 255, 128, 128, 128, 128, 128,
    170, 139, 241, 252, 236, 209, 255, 255, 128, 128, 128, 37, 116, 196, 243, 228, 255, 255, 255, 128, 128, 128, 1, 204, 254, 255, 245, 255, 128,
    128, 128, 128, 128, 207, 160, 250, 255, 238, 128, 128, 128, 128, 128, 128, 102, 103, 231, 255, 211, 171, 128, 128, 128, 128, 128, 1, 152, 252,
    255, 240, 255, 128, 128, 128, 128, 128, 177, 135, 243, 255, 234, 225, 128, 128, 128, 128, 128, 80, 129, 211, 255, 194, 224, 128, 128, 128, 128,
    128, 1, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128, 246, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128, 255, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 198, 35, 237, 223, 193, 187, 162, 160, 145, 155, 62, 131, 45, 198, 221, 172, 176, 220, 157, 252, 221, 1, 68, 47, 146, 208,
    149, 167, 221, 162, 255, 223, 128, 1, 149, 241, 255, 221, 224, 255, 255, 128, 128, 128, 184, 141, 234, 253, 222, 220, 255, 199, 128, 128, 128,
    81, 99, 181, 242, 176, 190, 249, 202, 255, 255, 128, 1, 129, 232, 253, 214, 197, 242, 196, 255, 255, 128, 99, 121, 210, 250, 201, 198, 255,
    202, 128, 128, 128, 23, 91, 163, 242, 170, 187, 247, 210, 255, 255, 128, 1, 200, 246, 255, 234, 255, 128, 128, 128, 128, 128, 109, 178, 241,
    255, 231, 245, 255, 255, 128, 128, 128, 44, 130, 201, 253, 205, 192, 255, 255, 128, 128, 128, 1, 132, 239, 251, 219, 209, 255, 165, 128, 128,
    128, 94, 136, 225, 251, 218, 190, 255, 255, 128, 128, 128, 22, 100, 174, 245, 186, 161, 255, 199, 128, 128, 128, 1, 182, 249, 255, 232, 235,
    128, 128, 128, 128, 128, 124, 143, 241, 255, 227, 234, 128, 128, 128, 128, 128, 35, 77, 181, 251, 193, 211, 255, 205, 128, 128, 128, 1, 157,
    247, 255, 236, 231, 255, 255, 128, 128, 128, 121, 141, 235, 255, 225, 227, 255, 255, 128, 128, 128, 45, 99, 188, 251, 195, 217, 255, 224, 128,
    128, 128, 1, 1, 251, 255, 213, 255, 128, 128, 128, 128, 128, 203, 1, 248, 255, 255, 128, 128, 128, 128, 128, 128, 137, 1, 177, 255, 224, 255,
    128, 128, 128, 128, 128, 253, 9, 248, 251, 207, 208, 255, 192, 128, 128, 128, 175, 13, 224, 243, 193, 185, 249, 198, 255, 255, 128, 73, 17,
    171, 221, 161, 179, 236, 167, 255, 234, 128, 1, 95, 247, 253, 212, 183, 255, 255, 128, 128, 128, 239, 90, 244, 250, 211, 209, 255, 255, 128,
    128, 128, 155, 77, 195, 248, 188, 195, 255, 255, 128, 128, 128, 1, 24, 239, 251, 218, 219, 255, 205, 128, 128, 128, 201, 51, 219, 255, 196,
    186, 128, 128, 128, 128, 128, 69, 46, 190, 239, 201, 218, 255, 228, 128, 128, 128, 1, 191, 251, 255, 255, 128, 128, 128, 128, 128, 128, 223,
    165, 249, 255, 213, 255, 128, 128, 128, 128, 128, 141, 124, 248, 255, 255, 128, 128, 128, 128, 128, 128, 1, 16, 248, 255, 255, 128, 128, 128,
    128, 128, 128, 190, 36, 230, 255, 236, 255, 128, 128, 128, 128, 128, 149, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128, 1, 226, 255, 128,
    128, 128, 128, 128, 128, 128, 128, 247, 192, 255, 128, 128, 128, 128, 128, 128, 128, 128, 240, 128, 255, 128, 128, 128, 128, 128, 128, 128,
    128, 1, 134, 252, 255, 255, 128, 128, 128, 128, 128, 128, 213, 62, 250, 255, 255, 128, 128, 128, 128, 128, 128, 55, 93, 255, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 202, 24, 213, 235, 186, 191, 220, 160, 240, 175, 255, 126, 38, 182, 232, 169, 184, 228, 174,
    255, 187, 128, 61, 46, 138, 219, 151, 178, 240, 170, 255, 216, 128, 1, 112, 230, 250, 199, 191, 247, 159, 255, 255, 128, 166, 109, 228, 252,
    211, 215, 255, 174, 128, 128, 128, 39, 77, 162, 232, 172, 180, 245, 178, 255, 255, 128, 1, 52, 220, 246, 198, 199, 249, 220, 255, 255, 128,
    124, 74, 191, 243, 183, 193, 250, 221, 255, 255, 128, 24, 71, 130, 219, 154, 170, 243, 182, 255, 255, 128, 1, 182, 225, 249, 219, 240, 255,
    224, 128, 128, 128, 149, 150, 226, 252, 216, 205, 255, 171, 128, 128, 128, 28, 108, 170, 242, 183, 194, 254, 223, 255, 255, 128, 1, 81, 230,
    252, 204, 203, 255, 192, 128, 128, 128, 123, 102, 209, 247, 188, 196, 255, 233, 128, 128, 128, 20, 95, 153, 243, 164, 173, 255, 203, 128, 128,
    128, 1, 222, 248, 255, 216, 213, 128, 128, 128, 128, 128, 168, 175, 246, 252, 235, 205, 255, 255, 128, 128, 128, 47, 116, 215, 255, 211, 212,
    255, 255, 128, 128, 128, 1, 121, 236, 253, 212, 214, 255, 255, 128, 128, 128, 141, 84, 213, 252, 201, 202, 255, 219, 128, 128, 128, 42, 80,
    160, 240, 162, 185, 255, 205, 128, 128, 128, 1, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128, 244, 1, 255, 128, 128, 128, 128, 128, 128, 128,
    128, 238, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128};
static const uint8_t COEF_UPDATE[1056] = {
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 176, 246, 255, 255, 255, 255, 255, 255, 255, 255, 255, 223, 241, 252, 255, 255, 255, 255, 255, 255, 255, 255, 249,
    253, 253, 255, 255, 255, 255, 255, 255, 255, 255, 255, 244, 252, 255, 255, 255, 255, 255, 255, 255, 255, 234, 254, 254, 255, 255, 255, 255,
    255, 255, 255, 255, 253, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 246, 254, 255, 255, 255, 255, 255, 255, 255, 255, 239, 253,
    254, 255, 255, 255, 255, 255, 255, 255, 255, 254, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 248, 254, 255, 255, 255, 255, 255,
    255, 255, 255, 251, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 253, 254,
    255, 255, 255, 255, 255, 255, 255, 255, 251, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255, 254, 255, 254, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 254, 253, 255, 254, 255, 255, 255, 255, 255, 255, 250, 255, 254, 255, 254, 255, 255, 255, 255, 255, 255, 254, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 217, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 225, 252, 241, 253, 255,
    255, 254, 255, 255, 255, 255, 234, 250, 241, 250, 253, 255, 253, 254, 255, 255, 255, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    223, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255, 238, 253, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255, 248, 254, 255, 255, 255,
    255, 255, 255, 255, 255, 249, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    253, 255, 255, 255, 255, 255, 255, 255, 255, 255, 247, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255, 252, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255, 253, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254, 253, 255, 255, 255, 255, 255, 255, 255, 255, 250, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 186, 251, 250, 255,
    255, 255, 255, 255, 255, 255, 255, 234, 251, 244, 254, 255, 255, 255, 255, 255, 255, 255, 251, 251, 243, 253, 254, 255, 254, 255, 255, 255,
    255, 255, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255, 236, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255, 251, 253, 253, 254, 254,
    255, 255, 255, 255, 255, 255, 255, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255, 254, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254, 254, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 248, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 250, 254, 252, 254, 255, 255, 255, 255, 255,
    255, 255, 248, 254, 249, 253, 255, 255, 255, 255, 255, 255, 255, 255, 253, 253, 255, 255, 255, 255, 255, 255, 255, 255, 246, 253, 253, 255,
    255, 255, 255, 255, 255, 255, 255, 252, 254, 251, 254, 254, 255, 255, 255, 255, 255, 255, 255, 254, 252, 255, 255, 255, 255, 255, 255, 255,
    255, 248, 254, 253, 255, 255, 255, 255, 255, 255, 255, 255, 253, 255, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255, 251, 254, 255, 255,
    255, 255, 255, 255, 255, 255, 245, 251, 254, 255, 255, 255, 255, 255, 255, 255, 255, 253, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 251, 253, 255, 255, 255, 255, 255, 255, 255, 255, 252, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 252, 255, 255, 255, 255, 255, 255, 255, 255, 255, 249, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 253, 255, 255, 255, 255, 255, 255, 255, 255, 250, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
/* 4 x 4 modes [the one above][the one on the left][9] */
static const uint8_t BMODE_PROB[900] = {
    231, 120, 48, 89, 115, 113, 120, 152, 112, 152, 179, 64, 126, 170, 118, 46, 70, 95, 175, 69, 143, 80, 85, 82, 72, 155, 103, 56, 58, 10, 171,
    218, 189, 17, 13, 152, 144, 71, 10, 38, 171, 213, 144, 34, 26, 114, 26, 17, 163, 44, 195, 21, 10, 173, 121, 24, 80, 195, 26, 62, 44, 64, 85,
    170, 46, 55, 19, 136, 160, 33, 206, 71, 63, 20, 8, 114, 114, 208, 12, 9, 226, 81, 40, 11, 96, 182, 84, 29, 16, 36, 134, 183, 89, 137, 98, 101,
    106, 165, 148, 72, 187, 100, 130, 157, 111, 32, 75, 80, 66, 102, 167, 99, 74, 62, 40, 234, 128, 41, 53, 9, 178, 241, 141, 26, 8, 107, 104, 79,
    12, 27, 217, 255, 87, 17, 7, 74, 43, 26, 146, 73, 166, 49, 23, 157, 65, 38, 105, 160, 51, 52, 31, 115, 128, 87, 68, 71, 44, 114, 51, 15, 186,
    23, 47, 41, 14, 110, 182, 183, 21, 17, 194, 66, 45, 25, 102, 197, 189, 23, 18, 22, 88, 88, 147, 150, 42, 46, 45, 196, 205, 43, 97, 183, 117,
    85, 38, 35, 179, 61, 39, 53, 200, 87, 26, 21, 43, 232, 171, 56, 34, 51, 104, 114, 102, 29, 93, 77, 107, 54, 32, 26, 51, 1, 81, 43, 31, 39, 28,
    85, 171, 58, 165, 90, 98, 64, 34, 22, 116, 206, 23, 34, 43, 166, 73, 68, 25, 106, 22, 64, 171, 36, 225, 114, 34, 19, 21, 102, 132, 188, 16, 76,
    124, 62, 18, 78, 95, 85, 57, 50, 48, 51, 193, 101, 35, 159, 215, 111, 89, 46, 111, 60, 148, 31, 172, 219, 228, 21, 18, 111, 112, 113, 77, 85,
    179, 255, 38, 120, 114, 40, 42, 1, 196, 245, 209, 10, 25, 109, 100, 80, 8, 43, 154, 1, 51, 26, 71, 88, 43, 29, 140, 166, 213, 37, 43, 154, 61,
    63, 30, 155, 67, 45, 68, 1, 209, 142, 78, 78, 16, 255, 128, 34, 197, 171, 41, 40, 5, 102, 211, 183, 4, 1, 221, 51, 50, 17, 168, 209, 192, 23,
    25, 82, 125, 98, 42, 88, 104, 85, 117, 175, 82, 95, 84, 53, 89, 128, 100, 113, 101, 45, 75, 79, 123, 47, 51, 128, 81, 171, 1, 57, 17, 5, 71,
    102, 57, 53, 41, 49, 115, 21, 2, 10, 102, 255, 166, 23, 6, 38, 33, 13, 121, 57, 73, 26, 1, 85, 41, 10, 67, 138, 77, 110, 90, 47, 114, 101, 29,
    16, 10, 85, 128, 101, 196, 26, 57, 18, 10, 102, 102, 213, 34, 20, 43, 117, 20, 15, 36, 163, 128, 68, 1, 26, 138, 31, 36, 171, 27, 166, 38, 44,
    229, 67, 87, 58, 169, 82, 115, 26, 59, 179, 63, 59, 90, 180, 59, 166, 93, 73, 154, 40, 40, 21, 116, 143, 209, 34, 39, 175, 57, 46, 22, 24, 128,
    1, 54, 17, 37, 47, 15, 16, 183, 34, 223, 49, 45, 183, 46, 17, 33, 183, 6, 98, 15, 32, 183, 65, 32, 73, 115, 28, 128, 23, 128, 205, 40, 3, 9,
    115, 51, 192, 18, 6, 223, 87, 37, 9, 115, 59, 77, 64, 21, 47, 104, 55, 44, 218, 9, 54, 53, 130, 226, 64, 90, 70, 205, 40, 41, 23, 26, 57, 54,
    57, 112, 184, 5, 41, 38, 166, 213, 30, 34, 26, 133, 152, 116, 10, 32, 134, 75, 32, 12, 51, 192, 255, 160, 43, 51, 39, 19, 53, 221, 26, 114, 32,
    73, 255, 31, 9, 65, 234, 2, 15, 1, 118, 73, 88, 31, 35, 67, 102, 85, 55, 186, 85, 56, 21, 23, 111, 59, 205, 45, 37, 192, 55, 38, 70, 124, 73,
    102, 1, 34, 98, 102, 61, 71, 37, 34, 53, 31, 243, 192, 69, 60, 71, 38, 73, 119, 28, 222, 37, 68, 45, 128, 34, 1, 47, 11, 245, 171, 62, 17, 19,
    70, 146, 85, 55, 62, 70, 75, 15, 9, 9, 64, 255, 184, 119, 16, 37, 43, 37, 154, 100, 163, 85, 160, 1, 63, 9, 92, 136, 28, 64, 32, 201, 85, 86,
    6, 28, 5, 64, 255, 25, 248, 1, 56, 8, 17, 132, 137, 255, 55, 116, 128, 58, 15, 20, 82, 135, 57, 26, 121, 40, 164, 50, 31, 137, 154, 133, 25,
    35, 218, 51, 103, 44, 131, 131, 123, 31, 6, 158, 86, 40, 64, 135, 148, 224, 45, 183, 128, 22, 26, 17, 131, 240, 154, 14, 1, 209, 83, 12, 13,
    54, 192, 255, 68, 47, 28, 45, 16, 21, 91, 64, 222, 7, 1, 197, 56, 21, 39, 155, 60, 138, 23, 102, 213, 85, 26, 85, 85, 128, 128, 32, 146, 171,
    18, 11, 7, 63, 144, 171, 4, 4, 246, 35, 27, 10, 146, 174, 171, 12, 26, 128, 190, 80, 35, 99, 180, 80, 126, 54, 45, 85, 126, 47, 87, 176, 51,
    41, 20, 32, 101, 75, 128, 139, 118, 146, 116, 128, 85, 56, 41, 15, 176, 236, 85, 37, 9, 62, 146, 36, 19, 30, 171, 255, 97, 27, 20, 71, 30, 17,
    119, 118, 255, 17, 18, 138, 101, 38, 60, 138, 55, 70, 43, 26, 142, 138, 45, 61, 62, 219, 1, 81, 188, 64, 32, 41, 20, 117, 151, 142, 20, 21,
    163, 112, 19, 12, 61, 195, 128, 48, 4, 24};
/* quantizer steps */
static const uint8_t DC_Q[128] = {
    4, 5, 6, 7, 8, 9, 10, 10, 11, 12, 13, 14, 15, 16, 17, 17, 18, 19, 20, 20, 21, 21, 22, 22, 23, 23, 24, 25, 25, 26, 27, 28, 29, 30, 31, 32, 33,
    34, 35, 36, 37, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67,
    68, 69, 70, 71, 72, 73, 74, 75, 76, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 91, 93, 95, 96, 98, 100, 101, 102, 104, 106, 108,
    110, 112, 114, 116, 118, 122, 124, 126, 128, 130, 132, 134, 136, 138, 140, 143, 145, 148, 151, 154, 157};
static const uint16_t AC_Q[128] = {
    4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
    41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 60, 62, 64, 66, 68, 70, 72, 74, 76, 78, 80, 82, 84, 86, 88, 90, 92, 94,
    96, 98, 100, 102, 104, 106, 108, 110, 112, 114, 116, 119, 122, 125, 128, 131, 134, 137, 140, 143, 146, 149, 152, 155, 158, 161, 164, 167, 170,
    173, 177, 181, 185, 189, 193, 197, 201, 205, 209, 213, 217, 221, 225, 229, 234, 239, 245, 249, 254, 259, 264, 269, 274, 279, 284};
enum { DC_PRED, V_PRED, H_PRED, TM_PRED, B_PRED };
enum { B_DC, B_TM, B_VE, B_HE, B_LD, B_RD, B_VR, B_VL, B_HD, B_HU };
static const uint8_t ZIGZAG[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
static const uint8_t BAND[17] = {0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 0};
static const uint8_t CAT3[4] = {173, 148, 140, 0}, CAT4[5] = {176, 155, 140, 135, 0}, CAT5[6] = {180, 157, 141, 134, 130, 0},
                     CAT6[12] = {254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0};
static const uint8_t *const CATS[4] = {CAT3, CAT4, CAT5, CAT6};
static const uint8_t IMPLIED[4] = {B_DC, B_VE, B_HE, B_TM}; /* the 4 x 4 mode a 16 x 16 one counts as next door */
/* the tree of 4 x 4 modes: pairs of the next node or, negative, a mode */
static const int8_t MODE_TREE[18] = {-B_DC, 2, -B_TM, 4, -B_VE, 6, 8, 12, -B_HE, 10, -B_RD, -B_VR, -B_LD, 14, -B_VL, 16, -B_HD, -B_HU};

/* ------------------------------------------------------------------ pictures of macroblocks */

/* Planes with a row above and columns on both sides: what is outside the picture is 127 above it,
 * 129 on its left. */
typedef struct frame {
    uint32_t mw, mh;
    size_t ys, cs;
    uint8_t *mem, *y, *u, *v;
} frame;

static int make_frame(frame *f, uint32_t w, uint32_t h) {
    uint8_t *p;
    uint64_t ny, nc;
    uint32_t i;
    f->mw = (w + 15) >> 4;
    f->mh = (h + 15) >> 4;
    f->ys = 16 * (size_t)f->mw + 32;
    f->cs = 8 * (size_t)f->mw + 16;
    ny = f->ys * (16 * (uint64_t)f->mh + 1);
    nc = f->cs * (8 * (uint64_t)f->mh + 1);
    if (!(f->mem = p = (uint8_t *)aim_array(ny + 2 * nc, 1, 0))) return AIMG_ERR_NOMEM;
    memset(p, 127, f->ys);
    f->y = p + f->ys + 16;
    p += ny;
    memset(p, 127, f->cs);
    f->u = p + f->cs + 8;
    p += nc;
    memset(p, 127, f->cs);
    f->v = p + f->cs + 8;
    for (i = 0; i < 16 * f->mh; i++) (f->y - 1)[i * f->ys] = 129;
    for (i = 0; i < 8 * f->mh; i++) (f->u - 1)[i * f->cs] = (f->v - 1)[i * f->cs] = 129;
    return AIMG_OK;
}

/* n x n pixels at d from the row above e and the column on its left */
static void predict(int mode, const uint8_t *e, size_t es, uint8_t *d, size_t ds, int n, int left, int above) {
    int x, y, dc = 0, k = 0;
    const uint8_t *const up = e - es;
    if (mode == DC_PRED) {
        const int sh = n == 16 ? 4 : 3;
        for (x = 0; x < n; x++) dc += (above ? up[x] : 0) + (left ? (e - 1)[(size_t)x * es] : 0);
        k = left + above;
        dc = !k ? 128 : (dc + (n * k >> 1)) >> (sh + k - 1);
    }
    for (y = 0; y < n; y++, d += ds, e += es) {
        if (mode == TM_PRED) {
            const int base = e[-1] - up[-1];
            for (x = 0; x < n; x++) d[x] = aim_clamp8(base + up[x]);
        } else if (mode == V_PRED) {
            memcpy(d, up, (size_t)n);
        } else {
            memset(d, mode == H_PRED ? e[-1] : dc, (size_t)n);
        }
    }
}

/* The 4 x 4 modes with a direction, pixel by pixel: 0 to 13 the average of edge samples i and i + 1,
 * 16 + i that of i - 1, i twice, i + 1. The edge goes from the bottom left (1) by the corner (5) to
 * the above right (13); both ends are there twice. */
#define T(i) (16 + (i))
static const uint8_t SHAPE[8][16] = {
    {T(6), T(7), T(8), T(9), T(6), T(7), T(8), T(9), T(6), T(7), T(8), T(9), T(6), T(7), T(8), T(9)},                 /* VE */
    {T(4), T(4), T(4), T(4), T(3), T(3), T(3), T(3), T(2), T(2), T(2), T(2), T(1), T(1), T(1), T(1)},                 /* HE */
    {T(7), T(8), T(9), T(10), T(8), T(9), T(10), T(11), T(9), T(10), T(11), T(12), T(10), T(11), T(12), T(13)},       /* LD */
    {T(5), T(6), T(7), T(8), T(4), T(5), T(6), T(7), T(3), T(4), T(5), T(6), T(2), T(3), T(4), T(5)},                 /* RD */
    {5, 6, 7, 8, T(5), T(6), T(7), T(8), T(4), 5, 6, 7, T(3), T(5), T(6), T(7)},                                      /* VR */
    {6, 7, 8, 9, T(7), T(8), T(9), T(10), 7, 8, 9, T(11), T(8), T(9), T(10), T(12)},                                  /* VL */
    {4, T(5), T(6), T(7), 3, T(4), 4, T(5), 2, T(3), 3, T(4), 1, T(2), 2, T(3)},                                      /* HD */
    {3, T(3), 2, T(2), 2, T(2), 1, T(1), 1, T(1), 0, 0, 0, 0, 0, 0},                                                  /* HU */
};
#undef T

typedef struct edge {
    uint8_t e[15];
    uint8_t avg[32];
} edge;

static void get_edge(edge *g, const uint8_t *p, size_t s, const uint8_t *right) { /* right: the four above and to the right */
    const uint8_t *const up = p - s;
    int i;
    for (i = 0; i < 4; i++) g->e[4 - i] = (p - 1)[(size_t)i * s];
    g->e[0] = g->e[1];
    memcpy(g->e + 5, up - 1, 5);
    memcpy(g->e + 10, right, 4);
    g->e[14] = g->e[13];
    for (i = 0; i < 14; i++) g->avg[i] = (uint8_t)((g->e[i] + g->e[i + 1] + 1) >> 1);
    for (i = 1; i < 14; i++) g->avg[16 + i] = (uint8_t)((g->e[i - 1] + 2 * g->e[i] + g->e[i + 1] + 2) >> 2);
}

static void predict4(const edge *g, int mode, uint8_t *d, size_t s) {
    int x, y, dc = 4;
    if (mode == B_DC) {
        for (x = 1; x < 5; x++) dc += g->e[x] + g->e[5 + x];
        for (y = 0; y < 4; y++, d += s) memset(d, dc >> 3, 4);
    } else if (mode == B_TM) {
        for (y = 0; y < 4; y++, d += s)
            for (x = 0; x < 4; x++) d[x] = aim_clamp8(g->e[4 - y] + g->e[6 + x] - g->e[5]);
    } else {
        const uint8_t *t = SHAPE[mode - B_VE];
        for (y = 0; y < 4; y++, d += s, t += 4)
            for (x = 0; x < 4; x++) d[x] = g->avg[t[x]];
    }
}

/* --- inverse transforms */

/* damaged files have coefficients that no picture has: their products wrap around */
#define MUL1(a) (((int32_t)((uint32_t)(a) * 20091u) >> 16) + (a))
#define MUL2(a) ((int32_t)((uint32_t)(a) * 35468u) >> 16)

static void idct_add(const int16_t *c, uint8_t *d, size_t s) {
    int t[16], i;
    for (i = 0; i < 4; i++) {
        const int a = c[i] + c[8 + i], b = c[i] - c[8 + i];
        const int e = MUL2(c[4 + i]) - MUL1(c[12 + i]), f = MUL1(c[4 + i]) + MUL2(c[12 + i]);
        t[i] = a + f, t[12 + i] = a - f, t[4 + i] = b + e, t[8 + i] = b - e;
    }
    for (i = 0; i < 4; i++, d += s) {
        const int *const p = t + 4 * i;
        const int a = p[0] + p[2] + 4, b = p[0] - p[2] + 4;
        const int e = MUL2(p[1]) - MUL1(p[3]), f = MUL1(p[1]) + MUL2(p[3]);
        d[0] = aim_clamp8(d[0] + ((a + f) >> 3)), d[3] = aim_clamp8(d[3] + ((a - f) >> 3));
        d[1] = aim_clamp8(d[1] + ((b + e) >> 3)), d[2] = aim_clamp8(d[2] + ((b - e) >> 3));
    }
}

/* the Y2 block to the first coefficients of 16 blocks */
static void iwht(const int16_t *c, int16_t *to) {
    int t[16], i;
    for (i = 0; i < 4; i++) {
        const int a = c[i] + c[12 + i], b = c[4 + i] + c[8 + i], e = c[4 + i] - c[8 + i], f = c[i] - c[12 + i];
        t[i] = a + b, t[8 + i] = a - b, t[4 + i] = f + e, t[12 + i] = f - e;
    }
    for (i = 0; i < 4; i++, to += 64) {
        const int *const p = t + 4 * i;
        const int a = p[0] + 3 + p[3], b = p[1] + p[2], e = p[1] - p[2], f = p[0] + 3 - p[3];
        to[0] = (int16_t)((a + b) >> 3), to[16] = (int16_t)((f + e) >> 3), to[32] = (int16_t)((a - b) >> 3), to[48] = (int16_t)((f - e) >> 3);
    }
}

/* --- the loop filter */

AIM_INLINE int s8(int v) { return v < -128 ? -128 : v > 127 ? 127 : v; }

/* one line across an edge, k from sample to sample. inner: an edge inside of a macroblock */
AIM_INLINE void filter_line(uint8_t *p, ptrdiff_t k, int simple, int inner, int limit, int inside, int hev) {
    const int p1 = p[-2 * k], p0 = p[-k], q0 = p[0], q1 = p[k];
    int a, b, c;
    if (4 * aim_abs(p0 - q0) + aim_abs(p1 - q1) > limit) return;
    if (!simple) {
        const int p3 = p[-4 * k], p2 = p[-3 * k], q2 = p[2 * k], q3 = p[3 * k];
        if (aim_abs(p3 - p2) > inside || aim_abs(p2 - p1) > inside || aim_abs(p1 - p0) > inside || aim_abs(q3 - q2) > inside || aim_abs(q2 - q1) > inside ||
            aim_abs(q1 - q0) > inside)
            return;
    }
    if (simple || aim_abs(p1 - p0) > hev || aim_abs(q1 - q0) > hev) { /* two samples change */
        a = 3 * (q0 - p0) + s8(p1 - q1);
        b = s8(a + 4) >> 3, c = s8(a + 3) >> 3;
        p[-k] = aim_clamp8(p0 + c);
        p[0] = aim_clamp8(q0 - b);
    } else if (inner) { /* four */
        a = 3 * (q0 - p0);
        b = s8(a + 4) >> 3, c = s8(a + 3) >> 3;
        p[-k] = aim_clamp8(p0 + c);
        p[0] = aim_clamp8(q0 - b);
        b = (b + 1) >> 1;
        p[-2 * k] = aim_clamp8(p1 + b);
        p[k] = aim_clamp8(q1 - b);
    } else { /* six */
        const int p2 = p[-3 * k], q2 = p[2 * k];
        a = s8(3 * (q0 - p0) + s8(p1 - q1));
        b = (27 * a + 63) >> 7;
        p[-k] = aim_clamp8(p0 + b), p[0] = aim_clamp8(q0 - b);
        b = (18 * a + 63) >> 7;
        p[-2 * k] = aim_clamp8(p1 + b), p[k] = aim_clamp8(q1 - b);
        b = (9 * a + 63) >> 7;
        p[-3 * k] = aim_clamp8(p2 + b), p[2 * k] = aim_clamp8(q2 - b);
    }
}
static void filter_edge(uint8_t *p, ptrdiff_t across, ptrdiff_t along, int n, int simple, int inner, int limit, int inside, int hev) {
    if (simple) for (; n; n--, p += along) filter_line(p, across, 1, 0, limit, 0, 0);
    else if (inner) for (; n; n--, p += along) filter_line(p, across, 0, 1, limit, inside, hev);
    else for (; n; n--, p += along) filter_line(p, across, 0, 0, limit, inside, hev);
}

/* all of the picture; how: for each macroblock its level and, 64, that inner edges are filtered */
static void filter_frame(const frame *f, const uint8_t *how, int simple, int sharp) {
    const ptrdiff_t ys = (ptrdiff_t)f->ys, cs = (ptrdiff_t)f->cs;
    uint32_t x, y;
    int i;
    for (y = 0; y < f->mh; y++)
        for (x = 0; x < f->mw; x++) {
            const int level = *how & 63, inner = *how++ & 64, hev = level >= 40 ? 2 : level >= 15;
            int inside = level, limit, wide;
            uint8_t *const p = f->y + 16 * y * f->ys + 16 * (size_t)x, *const u = f->u + 8 * y * f->cs + 8 * (size_t)x, *const v = f->v + (u - f->u);
            if (!level) continue;
            if (sharp) {
                inside >>= sharp > 4 ? 2 : 1;
                if (inside > 9 - sharp) inside = 9 - sharp;
            }
            if (inside < 1) inside = 1;
            limit = 2 * (2 * level + inside) + 1; /* twice, as filter_line counts */
            wide = limit + 8;
            if (x) {
                filter_edge(p, 1, ys, 16, simple, 0, wide, inside, hev);
                if (!simple) filter_edge(u, 1, cs, 8, 0, 0, wide, inside, hev), filter_edge(v, 1, cs, 8, 0, 0, wide, inside, hev);
            }
            if (inner) {
                for (i = 4; i < 16; i += 4) filter_edge(p + i, 1, ys, 16, simple, 1, limit, inside, hev);
                if (!simple) filter_edge(u + 4, 1, cs, 8, 0, 1, limit, inside, hev), filter_edge(v + 4, 1, cs, 8, 0, 1, limit, inside, hev);
            }
            if (y) {
                filter_edge(p, ys, 1, 16, simple, 0, wide, inside, hev);
                if (!simple) filter_edge(u, cs, 1, 8, 0, 0, wide, inside, hev), filter_edge(v, cs, 1, 8, 0, 0, wide, inside, hev);
            }
            if (inner) {
                for (i = 4; i < 16; i += 4) filter_edge(p + i * ys, ys, 1, 16, simple, 1, limit, inside, hev);
                if (!simple) filter_edge(u + 4 * cs, cs, 1, 8, 0, 1, limit, inside, hev), filter_edge(v + 4 * cs, cs, 1, 8, 0, 1, limit, inside, hev);
            }
        }
}

/* --- to RGB */

AIM_INLINE uint8_t six(int v) { return (uint8_t)((v & ~16383) == 0 ? v >> 6 : v < 0 ? 0 : 255); }
AIM_INLINE void yuv(int y, int u, int v, uint8_t *d) {
    y = (y * 19077) >> 8;
    d[0] = six(y + ((v * 26149) >> 8) - 14234);
    d[1] = six(y - ((u * 6419) >> 8) - ((v * 13320) >> 8) + 8708);
    d[2] = six(y + ((u * 33050) >> 8) - 17685);
}

/* a row of n chroma samples to w at full size; near: the chroma row next to it, far: the one behind */
static void chroma_row(const uint8_t *near, const uint8_t *far, uint32_t w, uint8_t *to) {
    uint32_t x;
    int a = near[0], b = far[0];
    to[0] = (uint8_t)((3 * a + b + 2) >> 2);
    for (x = 1; x <= (w - 1) >> 1; x++) {
        const int c = near[x], d = far[x], sum = a + b + c + d + 8;
        to[2 * x - 1] = (uint8_t)((((sum + 2 * (b + c)) >> 3) + a) >> 1);
        to[2 * x] = (uint8_t)((((sum + 2 * (a + d)) >> 3) + c) >> 1);
        a = c, b = d;
    }
    if (!(w & 1)) to[w - 1] = (uint8_t)((3 * a + b + 2) >> 2);
}

static int to_rgb(const frame *f, uint8_t *rgb, size_t stride, uint32_t w, uint32_t h, unsigned per) {
    uint8_t *const u = (uint8_t *)aim_array(w, 2, 0), *v;
    uint32_t x, y;
    if (!u) return AIMG_ERR_NOMEM;
    v = u + w;
    for (y = 0; y < h; y++) {
        const uint8_t *const s = f->y + y * f->ys;
        const size_t near = (y >> 1) * f->cs, far = y & 1 ? (y + 1 < h ? near + f->cs : near) : y ? near - f->cs : near;
        uint8_t *d = rgb + y * stride;
        chroma_row(f->u + near, f->u + far, w, u);
        chroma_row(f->v + near, f->v + far, w, v);
        for (x = 0; x < w; x++, d += per) yuv(s[x], u[x], v[x], d);
    }
    aim_free(u);
    return AIMG_OK;
}

/* ------------------------------------------------------------------ decoder */

typedef struct breader { /* the boolean decoder */
    const uint8_t *p, *end;
    uint64_t v;  /* the value, with n more bits behind its 8 */
    int n, pad;  /* pad: bits that were not in the data */
    uint32_t range;
} breader;

static void open_bits(breader *r, const uint8_t *p, size_t n) {
    memset(r, 0, sizeof *r);
    r->p = p, r->end = p + n;
    r->range = 255;
    r->n = -8;
}
AIM_NOINLINE static void more_bits(breader *r) {
    do {
        r->v <<= 8;
        if (r->p < r->end) r->v |= *r->p++;
        else r->pad += 8;
        r->n += 8;
    } while (r->n < 40);
}
AIM_INLINE int bit(breader *r, unsigned prob) {
    const uint32_t split = 1 + (((r->range - 1) * prob) >> 8);
    uint64_t big;
    unsigned sh;
    int one;
    if (AIM_UNLIKELY(r->n < 0)) more_bits(r);
    big = (uint64_t)split << r->n;
    one = r->v >= big;
    if (one) {
        r->v -= big;
        r->range -= split;
    } else {
        r->range = split;
    }
    sh = 7 - aim_high(r->range);
    r->range <<= sh;
    r->n -= (int)sh;
    return one;
}
static uint32_t literal(breader *r, int k) {
    uint32_t v = 0;
    while (k--) v = v << 1 | (uint32_t)bit(r, 128);
    return v;
}
static int maybe(breader *r, int k) { /* a flag, then a number with its sign; 0 without */
    int v = 0;
    if (bit(r, 128)) {
        v = (int)literal(r, k);
        if (bit(r, 128)) v = -v;
    }
    return v;
}
static int past_end(const breader *r) { return r->pad > r->n + 8; } /* bits were used that are not there */

/* the coefficients of a block from `first` on, multiplied; how many until the last one */
static int read_block(breader *r, const uint8_t *prob, int ctx, int first, const int *q, int16_t *c) {
    int n = first;
    const uint8_t *p = prob + 33 * BAND[n] + 11 * ctx;
    while (n < 16) {
        int v = 1;
        if (!bit(r, p[0])) return n; /* the last one was the last */
        while (!bit(r, p[1])) {
            if (++n == 16) return 16;
            p = prob + 33 * BAND[n];
        }
        if (bit(r, p[2])) {
            ctx = 2;
            if (!bit(r, p[3])) {
                v = !bit(r, p[4]) ? 2 : 3 + bit(r, p[5]);
            } else if (!bit(r, p[6])) {
                if (!bit(r, p[7])) {
                    v = 5 + bit(r, 159);
                } else {
                    v = 7 + 2 * bit(r, 165);
                    v += bit(r, 145);
                }
            } else {
                const int b1 = bit(r, p[8]), cat = 2 * b1 + bit(r, p[9 + b1]);
                const uint8_t *t;
                for (v = 0, t = CATS[cat]; *t; t++) v = 2 * v + bit(r, *t);
                v += 3 + (8 << cat);
            }
        } else {
            ctx = 1;
        }
        if (bit(r, 128)) v = -v;
        c[ZIGZAG[n]] = (int16_t)(v * q[n > 0]);
        n++;
        p = prob + 33 * BAND[n] + 11 * ctx;
    }
    return 16;
}

/* steps of the quantizers for an index: Y1, Y2, chroma, each DC and AC */
static int clip_q(int v) { return v < 0 ? 0 : v > 127 ? 127 : v; }
static void set_steps(int q[3][2], int at, const int *delta) {
    q[0][0] = DC_Q[clip_q(at + delta[0])];
    q[0][1] = AC_Q[clip_q(at)];
    q[1][0] = DC_Q[clip_q(at + delta[1])] * 2;
    q[1][1] = AC_Q[clip_q(at + delta[2])] * 155 / 100;
    if (q[1][1] < 8) q[1][1] = 8;
    q[2][0] = DC_Q[clip_q(at + delta[3])];
    if (q[2][0] > 132) q[2][0] = 132;
    q[2][1] = AC_Q[clip_q(at + delta[4])];
}

int aim_vp8_size(const uint8_t *p, size_t n, uint32_t *w, uint32_t *h) {
    if (n < 10) return AIMG_ERR_CORRUPT;
    if (p[0] & 1 || p[3] != 0x9d || p[4] != 1 || p[5] != 0x2a) return AIMG_ERR_CORRUPT; /* a key frame it must be */
    if ((p[0] >> 1 & 7) > 3 || !(p[0] & 16)) return AIMG_ERR_UNSUPPORTED;
    *w = aim_le16(p + 6) & 0x3fff;
    *h = aim_le16(p + 8) & 0x3fff;
    return *w && *h && aim_le24(p) >> 5 <= n - 10 ? AIMG_OK : AIMG_ERR_CORRUPT;
}

typedef struct vdec {
    frame f;
    breader head, part[8];
    uint8_t prob[1056];
    int q[4][3][2];
    uint8_t level[4][2]; /* of the loop filter, by segment and 4 x 4 prediction */
    uint8_t seg[3], seg_map, skip, skip_prob, simple, sharp, filter;
    uint32_t parts;
    uint8_t *nz, *modes, *how; /* above: 9 flags and 4 modes a macroblock */
} vdec;

static int read_header(vdec *d, const uint8_t *p, size_t n) {
    breader *const r = &d->head;
    const uint32_t first = aim_le24(p) >> 5;
    int seg_q[4] = {0, 0, 0, 0}, seg_l[4] = {0, 0, 0, 0}, delta[5], absolute = 0, segments, i, k, base, level, ref = 0, mode = 0;
    size_t at;
    open_bits(r, p + 10, first);
    literal(r, 2); /* the color space, and that clamping is not needed: it is done anyway */
    memset(d->seg, 255, 3);
    segments = bit(r, 128);
    if (segments) {
        d->seg_map = (uint8_t)bit(r, 128);
        if (bit(r, 128)) {
            absolute = bit(r, 128);
            for (i = 0; i < 4; i++) seg_q[i] = maybe(r, 7);
            for (i = 0; i < 4; i++) seg_l[i] = maybe(r, 6);
        }
        if (d->seg_map)
            for (i = 0; i < 3; i++)
                if (bit(r, 128)) d->seg[i] = (uint8_t)literal(r, 8);
    }
    d->simple = (uint8_t)bit(r, 128);
    level = (int)literal(r, 6);
    d->sharp = (uint8_t)literal(r, 3);
    d->filter = level != 0;
    if (bit(r, 128) && bit(r, 128)) { /* other levels for some macroblocks; the first of each four are for key frames */
        ref = maybe(r, 6);
        for (i = 0; i < 3; i++) maybe(r, 6);
        mode = maybe(r, 6);
        for (i = 0; i < 3; i++) maybe(r, 6);
    }
    d->parts = 1u << literal(r, 2);
    base = (int)literal(r, 7);
    for (i = 0; i < 5; i++) delta[i] = maybe(r, 4);
    for (i = 0; i < 4; i++) {
        const int l = segments ? (absolute ? seg_l[i] : level + seg_l[i]) : level;
        set_steps(d->q[i], segments ? (absolute ? seg_q[i] : base + seg_q[i]) : base, delta);
        for (k = 0; k < 2; k++) {
            const int v = l + ref + (k ? mode : 0);
            d->level[i][k] = (uint8_t)(v < 0 ? 0 : v > 63 ? 63 : v);
        }
    }
    bit(r, 128); /* for frames to come */
    for (i = 0; i < 1056; i++) d->prob[i] = bit(r, COEF_UPDATE[i]) ? (uint8_t)literal(r, 8) : COEF_PROB[i];
    d->skip = (uint8_t)bit(r, 128);
    if (d->skip) d->skip_prob = (uint8_t)literal(r, 8);
    /* sizes of all partitions but the last, then the partitions */
    at = 10 + (size_t)first;
    if (n - at < 3 * (d->parts - 1)) return AIMG_ERR_CORRUPT;
    p += at, n -= at;
    at = 3 * (d->parts - 1);
    for (i = 0; i < (int)d->parts; i++) {
        size_t size = n - at;
        if (i + 1 < (int)d->parts && aim_le24(p + 3 * i) < size) size = aim_le24(p + 3 * i);
        open_bits(&d->part[i], p + at, size);
        at += size;
    }
    return past_end(r) ? AIMG_ERR_CORRUPT : AIMG_OK;
}

/* the macroblock's modes; left: the four 4 x 4 modes of the one before */
static int read_modes(vdec *d, uint8_t *above, uint8_t *left, uint8_t *b, int *uv) {
    breader *const r = &d->head;
    int m, x, y;
    if (!bit(r, 145)) {
        m = B_PRED;
        for (y = 0; y < 4; y++)
            for (x = 0; x < 4; x++) {
                const uint8_t *const p = BMODE_PROB + 90 * above[x] + 9 * left[y];
                int i = 0;
                do i = MODE_TREE[i + bit(r, p[i >> 1])];
                while (i > 0);
                above[x] = left[y] = b[4 * y + x] = (uint8_t)-i;
            }
    } else {
        m = bit(r, 156) ? (bit(r, 128) ? TM_PRED : H_PRED) : bit(r, 163) ? V_PRED : DC_PRED;
        memset(above, IMPLIED[m], 4);
        memset(left, IMPLIED[m], 4);
    }
    *uv = !bit(r, 142) ? DC_PRED : !bit(r, 114) ? V_PRED : bit(r, 183) ? TM_PRED : H_PRED;
    return m;
}

static int decode_frame(vdec *d) {
    int16_t c[400];
    uint8_t b[16];
    uint32_t x, y;
    int i, k;
    const size_t ys = d->f.ys, cs = d->f.cs;
    memset(d->nz, 0, 9 * (size_t)d->f.mw);
    memset(d->modes, B_DC, 4 * (size_t)d->f.mw);
    for (y = 0; y < d->f.mh; y++) {
        breader *const r = &d->part[y & (d->parts - 1)];
        uint8_t left[9], left_modes[4];
        memset(left, 0, 9);
        memset(left_modes, B_DC, 4);
        for (x = 0; x < d->f.mw; x++) {
            uint8_t *const nz = d->nz + 9 * (size_t)x;
            uint8_t *const p = d->f.y + 16 * y * ys + 16 * (size_t)x;
            int seg = 0, skip = 0, mode, uv, any = 0, used[24];
            const int(*q)[2];
            if (d->seg_map) seg = bit(&d->head, d->seg[0]) ? 2 + bit(&d->head, d->seg[2]) : bit(&d->head, d->seg[1]);
            if (d->skip) skip = bit(&d->head, d->skip_prob);
            mode = read_modes(d, d->modes + 4 * (size_t)x, left_modes, b, &uv);
            q = (const int(*)[2])d->q[seg];
            memset(used, 0, sizeof used);
            if (skip) {
                memset(nz, 0, 8);
                memset(left, 0, 8);
                if (mode != B_PRED) nz[8] = left[8] = 0;
            } else {
                int first = 0;
                memset(c, 0, sizeof c);
                if (mode != B_PRED) {
                    const int n = read_block(r, d->prob + 264, nz[8] + left[8], 0, q[1], c + 384);
                    nz[8] = left[8] = n > 0;
                    if (n) iwht(c + 384, c);
                    first = 1;
                }
                for (i = 0; i < 16; i++) {
                    uint8_t *const a = &nz[i & 3], *const l = &left[i >> 2];
                    const int n = read_block(r, d->prob + (first ? 0 : 792), *a + *l, first, q[0], c + 16 * i);
                    *a = *l = n > first;
                    used[i] = n > first || c[16 * i];
                }
                for (i = 16; i < 24; i++) {
                    uint8_t *const a = &nz[4 + (i >> 1 & 2) + (i & 1)], *const l = &left[4 + (i >> 1 & 2) + (i >> 1 & 1)];
                    const int n = read_block(r, d->prob + 528, *a + *l, 0, q[2], c + 16 * i);
                    *a = *l = n > 0;
                    used[i] = n > 0;
                }
                for (i = 0; i < 24; i++) any |= used[i];
            }
            d->how[(size_t)y * d->f.mw + x] = (uint8_t)(d->level[seg][mode == B_PRED] | (any || mode == B_PRED ? 64 : 0));
            if (mode == B_PRED) {
                const uint8_t *const right = p - ys + 16; /* for the blocks at the right side of all four rows */
                for (i = 0; i < 16; i++) {
                    uint8_t *const t = p + 4 * (size_t)(i >> 2) * ys + 4 * (i & 3);
                    edge g;
                    get_edge(&g, t, ys, (i & 3) == 3 ? right : t - ys + 4);
                    predict4(&g, b[i], t, ys);
                    if (used[i]) idct_add(c + 16 * i, t, ys);
                }
            } else {
                predict(mode, p, ys, p, ys, 16, x > 0, y > 0);
                for (i = 0; i < 16; i++)
                    if (used[i]) idct_add(c + 16 * i, p + 4 * (size_t)(i >> 2) * ys + 4 * (i & 3), ys);
            }
            for (k = 0; k < 2; k++) {
                uint8_t *const t = (k ? d->f.v : d->f.u) + 8 * y * cs + 8 * (size_t)x;
                predict(uv, t, cs, t, cs, 8, x > 0, y > 0);
                for (i = 0; i < 4; i++)
                    if (used[16 + 4 * k + i]) idct_add(c + 256 + 64 * k + 16 * i, t + 4 * (size_t)(i >> 1) * cs + 4 * (i & 1), cs);
            }
        }
        memset(d->f.y + (16 * y + 15) * ys + 16 * (size_t)d->f.mw, d->f.y[(16 * y + 15) * ys + 16 * (size_t)d->f.mw - 1], 4); /* above right of the next row's last one */
        if (past_end(r) || past_end(&d->head)) return AIMG_ERR_CORRUPT;
    }
    return AIMG_OK;
}

int aim_vp8_decode(const uint8_t *p, size_t n, uint8_t *rgb, size_t stride, uint32_t w, uint32_t h, unsigned per) {
    vdec *const d = (vdec *)aim_calloc(sizeof *d);
    int rc = AIMG_ERR_NOMEM;
    if (!d) return rc;
    if (!(rc = read_header(d, p, n)) && !(rc = make_frame(&d->f, w, h))) {
        d->nz = (uint8_t *)aim_array(13 * (uint64_t)d->f.mw, 1, 0);
        d->how = (uint8_t *)aim_array((uint64_t)d->f.mw * d->f.mh, 1, 0);
        rc = AIMG_ERR_NOMEM;
        if (d->nz && d->how) {
            d->modes = d->nz + 9 * (size_t)d->f.mw;
            rc = decode_frame(d);
        }
        if (!rc) {
            if (d->filter) filter_frame(&d->f, d->how, d->simple, d->sharp);
            rc = to_rgb(&d->f, rgb, stride, w, h, per);
        }
    }
    aim_free(d->how);
    aim_free(d->nz);
    aim_free(d->f.mem);
    aim_free(d);
    return rc;
}

/* ------------------------------------------------------------------ encoder */

typedef struct bwriter { /* the boolean encoder */
    aim_buf b;
    uint32_t low, range; /* range - 1 */
    int n;               /* bits of low that are complete, less 8 */
} bwriter;

static void put(bwriter *w, int one, unsigned prob) {
    const uint32_t split = (w->range * prob) >> 8;
    unsigned sh;
    if (one) {
        w->low += split + 1;
        w->range -= split + 1;
    } else {
        w->range = split;
    }
    if (w->range >= 127) return;
    sh = 7 - aim_high(w->range + 1);
    w->range = ((w->range + 1) << sh) - 1;
    w->low <<= sh;
    if ((w->n += (int)sh) > 0) {
        const uint32_t v = w->low >> (8 + w->n);
        w->low -= v << (8 + w->n);
        w->n -= 8;
        if (v & 256 && !w->b.rc) { /* a carry into what is written */
            size_t i = w->b.n;
            while (i && w->b.p[--i] == 255) w->b.p[i] = 0;
            w->b.p[i]++;
        }
        aim_put8(&w->b, v);
    }
}
static void put_number(bwriter *w, uint32_t v, int k) {
    while (k--) put(w, v >> k & 1, 128);
}

/* the quantizer index for a quality of 0 to 100: about the file size JPEG users expect */
static const uint8_t VP8_QI[101] = {
    127, 103, 96, 92, 89, 86, 83, 81, 79, 77, 75, 73, 72, 70, 69, 68, 66, 65, 64, 63, 62, 61, 60, 59, 58, 57, 56, 55, 54, 53, 52, 51, 51, 50, 49,
    48, 48, 47, 46, 45, 45, 44, 43, 43, 42, 41, 41, 40, 40, 39, 38, 38, 37, 37, 36, 36, 35, 35, 34, 33, 33, 32, 32, 31, 31, 30, 30, 29, 29, 28, 28,
    28, 27, 27, 26, 26, 24, 23, 22, 21, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 0};

enum { YB = 0, Y2B = 1, UVB = 2, Y4B = 3, LAST = 24 }; /* block types: Y without DC, the DCs, chroma, all of Y */

typedef struct macro {
    uint8_t mode, uv, skip, clear, b[16];
} macro;

typedef struct venc {
    frame s, f; /* source, result */
    macro *mb;
    int16_t *levels; /* 25 blocks of 16 for each macroblock, zigzag order */
    uint8_t *above;  /* 9 flags and 4 modes for each column */
    uint8_t prob[1056];
    uint32_t stat[1056][2];
    uint16_t bits[257];           /* of an event of probability i / 256, in 1/256 */
    uint16_t token[4][8][3][12];  /* of each token with its sign and extra bits; [0] the end */
    uint16_t more[4][8][3];       /* that it is not the end */
    uint16_t mode4[10][10][10];
    int q[3][2];
    uint32_t inv[3][2], bias[3][2];
    int64_t lambda;
    int small; /* no 4 x 4 prediction: a file's first partition has a limit */
    int tries; /* 4 x 4 modes looked at closely */
} venc;

#define COST(e, one, p) ((uint32_t)(e)->bits[(one) ? 256 - (p) : (p)])

static void set_costs(venc *e) {
    unsigned t, b, c, i;
    for (t = 0; t < 4; t++)
        for (b = 0; b < 8; b++)
            for (c = 0; c < 3; c++) {
                const uint8_t *const p = e->prob + 11 * (3 * (8 * t + b) + c);
                uint16_t *const k = e->token[t][b][c];
                const uint32_t one = COST(e, 1, p[1]), big = one + COST(e, 1, p[2]) + 256, low = big + COST(e, 0, p[3]), high = big + COST(e, 1, p[3]);
                const uint32_t mid = high + COST(e, 0, p[6]), top = high + COST(e, 1, p[6]);
                k[0] = (uint16_t)COST(e, 0, p[0]);
                e->more[t][b][c] = (uint16_t)COST(e, 1, p[0]);
                k[1] = (uint16_t)COST(e, 0, p[1]);
                k[2] = (uint16_t)(one + COST(e, 0, p[2]) + 256);
                k[3] = (uint16_t)(low + COST(e, 0, p[4]));
                for (i = 0; i < 2; i++) k[4 + i] = (uint16_t)(low + COST(e, 1, p[4]) + COST(e, i, p[5]));
                for (i = 0; i < 2; i++) k[6 + i] = (uint16_t)(mid + COST(e, i, p[7]) + 256 * (i + 1));
                for (i = 0; i < 4; i++) k[8 + i] = (uint16_t)(top + COST(e, i >> 1, p[8]) + COST(e, i & 1, p[9 + (i >> 1)]) + 256 * (i == 3 ? 11 : i + 3));
            }
}

AIM_INLINE unsigned token_of(unsigned v) { return v < 5 ? v + 1 : v < 7 ? 6 : v < 11 ? 7 : v < 19 ? 8 : v < 35 ? 9 : v < 67 ? 10 : 11; }

static uint32_t block_cost(const venc *e, unsigned type, int ctx, int first, const int16_t *l, int n) { /* n: up to the last one that is not 0 */
    uint32_t r = 0;
    int i, zero = 0;
    for (i = first; i < n; i++) {
        const unsigned v = (unsigned)aim_abs(l[i]);
        if (!zero) r += e->more[type][BAND[i]][ctx];
        r += e->token[type][BAND[i]][ctx][token_of(v)];
        ctx = v > 1 ? 2 : (int)v;
        zero = !v;
    }
    return n < 16 ? r + e->token[type][BAND[i]][ctx][0] : r;
}

static int choice(bwriter *w, const uint8_t *p, uint32_t (*s)[2], unsigned k, int one) {
    if (w) put(w, one, p[k]);
    else s[k][one]++;
    return one;
}

/* a block's tokens, written or (w NULL) counted; whether there are any */
static int code_block(venc *e, bwriter *w, unsigned type, int ctx, int first, const int16_t *l) {
    int n = 16, i, zero = 0;
    while (n > first && !l[n - 1]) n--;
    for (i = first; i <= n && i < 16; i++) {
        const unsigned at = 11 * (3 * (8 * type + BAND[i]) + (unsigned)ctx), v = (unsigned)aim_abs(l[i]);
        const uint8_t *const p = e->prob + at;
        uint32_t(*const s)[2] = e->stat + at;
        if (!zero && !choice(w, p, s, 0, i < n)) break;
        ctx = v > 1 ? 2 : (int)v;
        zero = !v;
        if (!choice(w, p, s, 1, v > 0)) continue;
        if (choice(w, p, s, 2, v > 1)) {
            const uint8_t *t = NULL;
            unsigned extra = 0, k;
            if (!choice(w, p, s, 3, v > 4)) {
                if (choice(w, p, s, 4, v > 2)) choice(w, p, s, 5, v > 3);
            } else if (!choice(w, p, s, 6, v > 10)) {
                static const uint8_t CAT1[2] = {159, 0}, CAT2[3] = {165, 145, 0};
                choice(w, p, s, 7, v > 6);
                t = v > 6 ? CAT2 : CAT1;
                extra = v > 6 ? v - 7 : v - 5;
            } else {
                const unsigned cat = v < 19 ? 0 : v < 35 ? 1 : v < 67 ? 2 : 3;
                choice(w, p, s, 8, cat > 1);
                choice(w, p, s, 9 + (cat >> 1), (int)(cat & 1));
                t = CATS[cat];
                extra = v - 3 - (8u << cat);
            }
            if (t && w) {
                for (k = 0; t[k]; k++) {
                }
                while (k--) put(w, extra >> k & 1, *t++);
            }
        }
        if (w) put(w, l[i] < 0, 128);
    }
    return n > first;
}

/* the forward transform of source - prediction: 8 times the average in [0] */
static void fdct4(const uint8_t *s, size_t ss, const uint8_t *p, size_t ps, int32_t *c) {
    int32_t t[16];
    int i;
    for (i = 0; i < 4; i++, s += ss, p += ps) {
        const int a = s[0] - p[0], b = s[1] - p[1], d = s[2] - p[2], f = s[3] - p[3];
        t[4 * i] = (a + f + b + d) * 8;
        t[4 * i + 2] = (a + f - b - d) * 8;
        t[4 * i + 1] = ((b - d) * 2217 + (a - f) * 5352 + 256) >> 9;
        t[4 * i + 3] = ((a - f) * 2217 - (b - d) * 5352 + 256) >> 9;
    }
    for (i = 0; i < 4; i++) {
        const int a = t[i] + t[12 + i], b = t[4 + i] + t[8 + i], d = t[4 + i] - t[8 + i], f = t[i] - t[12 + i];
        c[i] = (a + b + 7) >> 4;
        c[8 + i] = (a - b + 7) >> 4;
        c[4 + i] = (d * 2217 + f * 5352 + 32768) >> 16;
        c[12 + i] = (f * 2217 - d * 5352 + 32768) >> 16;
    }
}
static void fwht(const int32_t *c, int32_t *to) { /* of the first of each 16 */
    int32_t t[16];
    int i;
    for (i = 0; i < 4; i++) {
        const int32_t *const p = c + 64 * i;
        const int a = p[0] + p[48], b = p[16] + p[32], d = p[16] - p[32], f = p[0] - p[48];
        t[4 * i] = a + b, t[4 * i + 2] = a - b, t[4 * i + 1] = f + d, t[4 * i + 3] = f - d;
    }
    for (i = 0; i < 4; i++) {
        const int a = t[i] + t[12 + i], b = t[4 + i] + t[8 + i], d = t[4 + i] - t[8 + i], f = t[i] - t[12 + i];
        to[i] = (a + b) >> 1, to[8 + i] = (a - b) >> 1, to[4 + i] = (f + d) >> 1, to[12 + i] = (f - d) >> 1;
    }
}

/* levels, and in back what the decoder makes of them; up to the last one that is not 0 */
static int quantize(const venc *e, int kind, const int32_t *c, int first, int16_t *l, int16_t *back) {
    int i, n = first;
    for (i = first; i < 16; i++) {
        const int j = ZIGZAG[i], k = i > 0;
        const uint32_t a = (uint32_t)aim_abs(c[j]);
        uint32_t v = (a * e->inv[kind][k] + e->bias[kind][k]) >> 17;
        if (v > 2047) v = 2047;
        l[i] = (int16_t)(c[j] < 0 ? -(int)v : (int)v);
        back[j] = (int16_t)(l[i] * e->q[kind][k]);
        if (v) n = i + 1;
    }
    if (first) l[0] = 0;
    return n;
}

static uint32_t sse(const uint8_t *a, size_t as, const uint8_t *b, size_t bs, int w, int h) {
    uint32_t d = 0;
    int x;
    for (; h; h--, a += as, b += bs)
        for (x = 0; x < w; x++) d += (uint32_t)((a[x] - b[x]) * (a[x] - b[x]));
    return d;
}

#define SCORE(e, d, r) ((int64_t)(d) * 256 + (e)->lambda * (int64_t)(r))

static void copy_block(const uint8_t *s, size_t ss, uint8_t *d, size_t ds, int n) {
    int i;
    for (i = 0; i < n; i++, s += ss, d += ds) memcpy(d, s, (size_t)n);
}

/* the best 16 x 16 mode: levels to l, pixels to out (16 a row) */
static int64_t try16(const venc *e, const uint8_t *src, const uint8_t *at, int left, int above, const uint8_t *nz, const uint8_t *nl, macro *m, int16_t *l,
                     uint8_t *out) {
    static const uint8_t HEAD[4][3] = {{0, 0, 2}, {0, 1, 2}, {1, 0, 0}, {1, 1, 0}}; /* the modes' bits */
    const size_t s = e->f.ys;
    int64_t best = INT64_MAX;
    int mode, i;
    for (mode = 0; mode < 4; mode++) {
        uint8_t px[256], a[4], b[4];
        int32_t c[256], dc[16];
        int16_t t[25 * 16], back[256], bdc[16];
        uint32_t r;
        int64_t score;
        int n;
        r = COST(e, 1, 145) + COST(e, HEAD[mode][0], 156) + COST(e, HEAD[mode][1], HEAD[mode][0] ? 128 : 163);
        predict(mode, at, s, px, 16, 16, left, above);
        for (i = 0; i < 16; i++) fdct4(src + 4 * (size_t)(i >> 2) * s + 4 * (i & 3), s, px + 16 * (i & 12) + 4 * (i & 3), 16, c + 16 * i);
        fwht(c, dc);
        n = quantize(e, 1, dc, 0, t + 16 * LAST, bdc);
        r += block_cost(e, Y2B, nz[8] + nl[8], 0, t + 16 * LAST, n);
        iwht(bdc, back);
        memcpy(a, nz, 4);
        memcpy(b, nl, 4);
        for (i = 0; i < 16; i++) {
            n = quantize(e, 0, c + 16 * i, 1, t + 16 * i, back + 16 * i);
            r += block_cost(e, YB, a[i & 3] + b[i >> 2], 1, t + 16 * i, n);
            a[i & 3] = b[i >> 2] = n > 1;
            if (n > 1 || back[16 * i]) idct_add(back + 16 * i, px + 16 * (i & 12) + 4 * (i & 3), 16);
        }
        score = SCORE(e, sse(src, s, px, 16, 16, 16), r);
        if (score < best) {
            best = score;
            m->mode = (uint8_t)mode;
            memcpy(l, t, 256 * sizeof *l);
            memcpy(l + 16 * LAST, t + 16 * LAST, 16 * sizeof *l);
            memcpy(out, px, 256);
        }
    }
    return best;
}

/* 4 x 4 modes, block after block into the result; stops when it gets worse than `most` */
static int64_t try4(const venc *e, const uint8_t *src, uint8_t *at, const uint8_t *nz, const uint8_t *nl, const uint8_t *ma, const uint8_t *ml, macro *m, int16_t *l,
                    int64_t most) {
    const size_t s = e->f.ys;
    uint8_t a[4], b[4], up[4], side[4];
    int64_t sum = SCORE(e, 0, COST(e, 0, 145));
    int i, mode;
    memcpy(a, nz, 4), memcpy(b, nl, 4), memcpy(up, ma, 4), memcpy(side, ml, 4);
    for (i = 0; i < 16; i++) {
        const int x = i & 3, y = i >> 2;
        const uint8_t *const from = src + 4 * (size_t)y * s + 4 * x;
        uint8_t *const to = at + 4 * (size_t)y * s + 4 * x, keep[16], all[10][16], order[10];
        int64_t best = INT64_MAX, first[10];
        int any = 0, k;
        edge g;
        get_edge(&g, to, s, x == 3 ? at - s + 16 : to - s + 4);
        for (mode = 0; mode < 10; mode++) { /* the most promising ones, by the bare prediction */
            int64_t v;
            predict4(&g, mode, all[mode], 4);
            v = SCORE(e, sse(from, s, all[mode], 4, 4, 4), 4 * e->mode4[up[x]][side[y]][mode]);
            for (k = mode; k && first[k - 1] > v; k--) first[k] = first[k - 1], order[k] = order[k - 1];
            first[k] = v, order[k] = (uint8_t)mode;
        }
        for (k = 0; k < e->tries; k++) {
            uint8_t *const px = all[mode = order[k]];
            int32_t c[16];
            int16_t t[16], back[16];
            const uint32_t r = e->mode4[up[x]][side[y]][mode];
            int64_t score;
            int n;
            fdct4(from, s, px, 4, c);
            n = quantize(e, 0, c, 0, t, back);
            if (n) idct_add(back, px, 4);
            score = SCORE(e, sse(from, s, px, 4, 4, 4), r + block_cost(e, Y4B, a[x] + b[y], 0, t, n));
            if (score < best) {
                best = score;
                any = n > 0;
                m->b[i] = (uint8_t)mode;
                memcpy(l + 16 * i, t, sizeof t);
                memcpy(keep, px, 16);
            }
        }
        if ((sum += best) >= most) return INT64_MAX;
        up[x] = side[y] = m->b[i];
        a[x] = b[y] = (uint8_t)any;
        copy_block(keep, 4, to, s, 4);
    }
    return sum;
}

static void try_chroma(const venc *e, const uint8_t *const src[2], uint8_t *const at[2], int left, int above, const uint8_t *nz, const uint8_t *nl, macro *m,
                       int16_t *l) {
    const size_t s = e->f.cs;
    int64_t best = INT64_MAX;
    uint8_t keep[2][64] = {{0}}; /* always set by the first mode; GCC at -O3 does not see it and warns */
    int mode, k, i;
    for (mode = 0; mode < 4; mode++) {
        uint8_t px[2][64];
        int16_t t[128];
        uint32_t d = 0, r = COST(e, mode != DC_PRED, 142);
        int64_t score;
        if (mode != DC_PRED) r += COST(e, mode != V_PRED, 114);
        if (mode > V_PRED) r += COST(e, mode == TM_PRED, 183);
        for (k = 0; k < 2; k++) {
            uint8_t a[2], b[2];
            memcpy(a, nz + 4 + 2 * k, 2), memcpy(b, nl + 4 + 2 * k, 2);
            predict(mode, at[k], s, px[k], 8, 8, left, above);
            for (i = 0; i < 4; i++) {
                int32_t c[16];
                int16_t back[16];
                uint8_t *const p = px[k] + 16 * (i & 2) + 4 * (i & 1);
                int n;
                fdct4(src[k] + 4 * (size_t)(i >> 1) * s + 4 * (i & 1), s, p, 8, c);
                n = quantize(e, 2, c, 0, t + 64 * k + 16 * i, back);
                r += block_cost(e, UVB, a[i & 1] + b[i >> 1], 0, t + 64 * k + 16 * i, n);
                a[i & 1] = b[i >> 1] = n > 0;
                if (n) idct_add(back, p, 8);
            }
            d += sse(src[k], s, px[k], 8, 8, 8);
        }
        score = SCORE(e, d, r);
        if (score < best) {
            best = score;
            m->uv = (uint8_t)mode;
            memcpy(l, t, sizeof t);
            memcpy(keep, px, sizeof keep);
        }
    }
    for (k = 0; k < 2; k++) copy_block(keep[k], 8, at[k], s, 8);
}

/* the blocks of a macroblock as tokens, and the flags for its neighbours */
static int code_macro(venc *e, bwriter *w, const macro *m, const int16_t *l, uint8_t *nz, uint8_t *nl) {
    const int four = m->mode == B_PRED;
    int i, any = 0;
    if (!four) any |= nz[8] = nl[8] = (uint8_t)code_block(e, w, Y2B, nz[8] + nl[8], 0, l + 16 * LAST);
    for (i = 0; i < 16; i++) any |= nz[i & 3] = nl[i >> 2] = (uint8_t)code_block(e, w, four ? Y4B : YB, nz[i & 3] + nl[i >> 2], !four, l + 16 * i);
    for (i = 16; i < 24; i++) {
        uint8_t *const a = &nz[4 + (i >> 1 & 2) + (i & 1)], *const b = &nl[4 + (i >> 1 & 2) + (i >> 1 & 1)];
        any |= *a = *b = (uint8_t)code_block(e, w, UVB, *a + *b, 0, l + 16 * i);
    }
    return any;
}

/* chooses modes and levels for everything and counts the tokens */
static void decide(venc *e) {
    const size_t ys = e->f.ys, cs = e->f.cs;
    uint32_t x, y;
    memset(e->stat, 0, sizeof e->stat);
    memset(e->above, 0, 9 * (size_t)e->f.mw);
    memset(e->above + 9 * (size_t)e->f.mw, B_DC, 4 * (size_t)e->f.mw);
    for (y = 0; y < e->f.mh; y++) {
        uint8_t nl[9], ml[4];
        memset(nl, 0, 9);
        memset(ml, B_DC, 4);
        for (x = 0; x < e->f.mw; x++) {
            macro *const m = &e->mb[(size_t)y * e->f.mw + x];
            int16_t *const l = e->levels + 400 * ((size_t)y * e->f.mw + x);
            uint8_t *const nz = e->above + 9 * (size_t)x, *const ma = e->above + 9 * (size_t)e->f.mw + 4 * (size_t)x;
            const size_t yo = 16 * y * ys + 16 * (size_t)x, co = 8 * y * cs + 8 * (size_t)x;
            uint8_t *const p = e->f.y + yo, *const c[2] = {e->f.u + co, e->f.v + co};
            const uint8_t *const sc[2] = {e->s.u + co, e->s.v + co};
            if (m->clear) { /* nobody will see it: what costs least */
                memset(l, 0, 400 * sizeof *l);
                m->mode = m->uv = DC_PRED;
                predict(DC_PRED, p, ys, p, ys, 16, x > 0, y > 0);
                predict(DC_PRED, c[0], cs, c[0], cs, 8, x > 0, y > 0);
                predict(DC_PRED, c[1], cs, c[1], cs, 8, x > 0, y > 0);
            } else {
                uint8_t px[256] = {0}; /* always set by try16, as keep in try_chroma */
                int16_t l4[256];
                macro m4;
                const int64_t score = try16(e, e->s.y + yo, p, x > 0, y > 0, nz, nl, m, l, px);
                if (!e->small && try4(e, e->s.y + yo, p, nz, nl, ma, ml, &m4, l4, score) < score) {
                    memcpy(m->b, m4.b, 16);
                    m->mode = B_PRED;
                    memcpy(l, l4, sizeof l4);
                } else {
                    copy_block(px, 16, p, ys, 16);
                }
                try_chroma(e, sc, c, x > 0, y > 0, nz, nl, m, l + 256);
            }
            if (m->mode == B_PRED) {
                memcpy(ma, m->b + 12, 4);
                ml[0] = m->b[3], ml[1] = m->b[7], ml[2] = m->b[11], ml[3] = m->b[15];
            } else {
                memset(ma, IMPLIED[m->mode], 4);
                memset(ml, IMPLIED[m->mode], 4);
            }
            m->skip = 1;
            {
                int i;
                for (i = 0; i < 400 && m->skip; i++)
                    if (l[i] && (i < 384 || m->mode != B_PRED)) m->skip = 0;
            }
            if (m->skip) {
                memset(nz, 0, 8);
                memset(nl, 0, 8);
                if (m->mode != B_PRED) nz[8] = nl[8] = 0;
            } else {
                code_macro(e, NULL, m, l, nz, nl);
            }
        }
        memset(e->f.y + (16 * y + 15) * ys + 16 * (size_t)e->f.mw, e->f.y[(16 * y + 15) * ys + 16 * (size_t)e->f.mw - 1], 4);
    }
}

/* the probabilities that make the counted tokens shortest, telling the decoder included */
static void best_probs(venc *e) {
    int i;
    for (i = 0; i < 1056; i++) {
        const uint64_t a = e->stat[i][0], b = e->stat[i][1];
        const unsigned old = COEF_PROB[i];
        unsigned p = a + b ? (unsigned)((a * 255 + (a + b) / 2) / (a + b)) : old;
        if (p < 1) p = 1;
        e->prob[i] = a * COST(e, 0, p) + b * COST(e, 1, p) + COST(e, 1, COEF_UPDATE[i]) + 8 * 256 < a * COST(e, 0, old) + b * COST(e, 1, old) + COST(e, 0, COEF_UPDATE[i])
                         ? (uint8_t)p
                         : (uint8_t)old;
    }
}

/* the source as Y, U, V in whole macroblocks; pixels nobody sees take the color of their neighbours */
static void import(venc *e, const uint8_t *rgba, uint32_t w, uint32_t h) {
    uint32_t mx, my;
    int x, y;
    for (my = 0; my < e->s.mh; my++)
        for (mx = 0; mx < e->s.mw; mx++) {
            uint8_t t[17 * 16 * 4];
            uint32_t sum[3] = {0, 0, 0}, seen = 0;
            uint8_t *const yp = e->s.y + 16 * my * e->s.ys + 16 * (size_t)mx, *const up = e->s.u + 8 * my * e->s.cs + 8 * (size_t)mx,
                           *const vp = e->s.v + 8 * my * e->s.cs + 8 * (size_t)mx;
            for (y = 0; y < 16; y++)
                for (x = 0; x < 16; x++) {
                    const uint8_t *const s = rgba + 4 * ((size_t)aim_min(16 * my + (uint32_t)y, h - 1) * w + aim_min(16 * mx + (uint32_t)x, w - 1));
                    memcpy(t + 64 * y + 4 * x, s, 4);
                    if (s[3]) sum[0] += s[0], sum[1] += s[1], sum[2] += s[2], seen++;
                }
            e->mb[(size_t)my * e->s.mw + mx].clear = !seen;
            for (y = 0; y < 256 && seen < 256; y++)
                if (!t[4 * y + 3])
                    for (x = 0; x < 3; x++) t[4 * y + x] = (uint8_t)(seen ? (sum[x] + seen / 2) / seen : 128);
            for (y = 0; y < 16; y++)
                for (x = 0; x < 16; x++) {
                    const uint8_t *const s = t + 64 * y + 4 * x;
                    yp[(size_t)y * e->s.ys + (size_t)x] = (uint8_t)((16839 * s[0] + 33059 * s[1] + 6420 * s[2] + (16 << 16) + 32768) >> 16);
                }
            for (y = 0; y < 8; y++)
                for (x = 0; x < 8; x++) {
                    const uint8_t *const s = t + 128 * y + 8 * x;
                    const int r = s[0] + s[4] + s[64] + s[68], g = s[1] + s[5] + s[65] + s[69], b = s[2] + s[6] + s[66] + s[70];
                    up[(size_t)y * e->s.cs + (size_t)x] = aim_clamp8((-9719 * r - 19081 * g + 28800 * b + (128 << 18) + (1 << 17)) >> 18);
                    vp[(size_t)y * e->s.cs + (size_t)x] = aim_clamp8((28800 * r - 24116 * g - 4684 * b + (128 << 18) + (1 << 17)) >> 18);
                }
        }
}

/* the loop filter level whose result is nearest to the source, on a part of a large picture */
static int best_level(const venc *e, int guess, int *rc) {
    const uint32_t rows = aim_min(e->f.mh, 4096 / e->f.mw + 1), top = (e->f.mh - rows) / 2, macros = rows * e->f.mw;
    const size_t yo = 16 * top * e->f.ys, co = 8 * top * e->f.cs;
    uint8_t *const how = (uint8_t *)aim_malloc(macros);
    uint64_t least = UINT64_MAX;
    frame t;
    int level = guess, best = 0, step, turn, i;
    uint32_t k;
    if (!how || (*rc = make_frame(&t, 16 * e->f.mw, 16 * rows)) != 0) {
        aim_free(how);
        *rc = AIMG_ERR_NOMEM;
        return 0;
    }
    /* up or down from the guess as long as it gets better, then half steps */
    for (step = guess / 3 + 1, turn = 0, i = 0; i < 9; i++) {
        uint64_t d = 0;
        for (k = 0; k < macros; k++) {
            const macro *const m = &e->mb[(size_t)top * e->f.mw + k];
            how[k] = (uint8_t)(level | (m->mode == B_PRED || !m->skip ? 64 : 0));
        }
        for (k = 0; k < 16 * rows; k++) memcpy(t.y + k * t.ys, e->f.y + yo + k * t.ys, 16 * (size_t)t.mw);
        for (k = 0; k < 8 * rows; k++) memcpy(t.u + k * t.cs, e->f.u + co + k * t.cs, 8 * (size_t)t.mw), memcpy(t.v + k * t.cs, e->f.v + co + k * t.cs, 8 * (size_t)t.mw);
        filter_frame(&t, how, 0, 0);
        for (k = 0; k < rows; k++) {
            uint32_t x;
            for (x = 0; x < t.mw; x++) {
                const size_t a = 16 * k * t.ys + 16 * (size_t)x, b = 8 * k * t.cs + 8 * (size_t)x;
                d += sse(t.y + a, t.ys, e->s.y + yo + a, t.ys, 16, 16) + sse(t.u + b, t.cs, e->s.u + co + b, t.cs, 8, 8) +
                     sse(t.v + b, t.cs, e->s.v + co + b, t.cs, 8, 8);
            }
        }
        if (d < least) {
            least = d;
            best = level;
        } else {
            if (turn++) step /= 2;
            step = -step;
        }
        if (!step) break;
        level = best + step;
        if (level < 0) level = 0;
        if (level > 63) level = 63;
        if (level == best) break;
    }
    aim_free(t.mem);
    aim_free(how);
    return best;
}

/* the way through the tree of 4 x 4 modes: nodes and bits from the leaf up; how many */
static int mode_path(int mode, uint8_t *node, uint8_t *way) {
    int n = 0, i = 0;
    while (MODE_TREE[i] != -mode) i++;
    for (;;) {
        node[n] = (uint8_t)(i >> 1);
        way[n++] = i & 1;
        if (i < 2) return n;
        mode = i & ~1;
        for (i = 0; MODE_TREE[i] != mode; i++) {
        }
    }
}

/* the header and all modes */
static void write_first(venc *e, bwriter *w, int index, int level) {
    uint32_t x, y, skips = 0, i;
    const uint32_t count = e->f.mw * e->f.mh;
    unsigned prob;
    put_number(w, 0, 3); /* colors, clamping; no segments */
    put_number(w, 0, 1); /* the normal loop filter */
    put_number(w, (uint32_t)level, 6);
    put_number(w, 0, 3 + 1 + 2); /* sharpness, no level changes, one token partition */
    put_number(w, (uint32_t)index, 7);
    put_number(w, 0, 5 + 1); /* no other quantizers; nothing for frames to come */
    for (i = 0; i < 1056; i++) {
        put(w, e->prob[i] != COEF_PROB[i], COEF_UPDATE[i]);
        if (e->prob[i] != COEF_PROB[i]) put_number(w, e->prob[i], 8);
    }
    for (i = 0; i < count; i++) skips += e->mb[i].skip;
    prob = (unsigned)(((uint64_t)(count - skips) * 255 + count / 2) / count);
    if (!prob) prob = 1;
    put_number(w, 1, 1);
    put_number(w, prob, 8);
    memset(e->above, B_DC, 4 * (size_t)e->f.mw);
    for (y = 0; y < e->f.mh; y++) {
        uint8_t left[4];
        memset(left, B_DC, 4);
        for (x = 0; x < e->f.mw; x++) {
            const macro *const m = &e->mb[(size_t)y * e->f.mw + x];
            uint8_t *const above = e->above + 4 * (size_t)x;
            put(w, m->skip, prob);
            put(w, m->mode != B_PRED, 145);
            if (m->mode == B_PRED) {
                for (i = 0; i < 16; i++) {
                    const uint8_t *const p = BMODE_PROB + 90 * above[i & 3] + 9 * left[i >> 2];
                    uint8_t node[9], way[9];
                    int n = mode_path(m->b[i], node, way);
                    while (n--) put(w, way[n], p[node[n]]);
                    above[i & 3] = left[i >> 2] = m->b[i];
                }
            } else {
                put(w, m->mode >= H_PRED, 156);
                put(w, m->mode == V_PRED || m->mode == TM_PRED, m->mode >= H_PRED ? 128 : 163);
                memset(above, IMPLIED[m->mode], 4);
                memset(left, IMPLIED[m->mode], 4);
            }
            put(w, m->uv != DC_PRED, 142);
            if (m->uv != DC_PRED) put(w, m->uv != V_PRED, 114);
            if (m->uv > V_PRED) put(w, m->uv == TM_PRED, 183);
        }
    }
    put_number(w, 0, 24); /* everything out of the encoder */
}

static void write_tokens(venc *e, bwriter *w) {
    uint32_t x, y;
    memset(e->above, 0, 9 * (size_t)e->f.mw);
    for (y = 0; y < e->f.mh && !w->b.rc; y++) {
        uint8_t left[9];
        memset(left, 0, 9);
        for (x = 0; x < e->f.mw; x++) {
            const macro *const m = &e->mb[(size_t)y * e->f.mw + x];
            uint8_t *const nz = e->above + 9 * (size_t)x;
            if (m->skip) {
                memset(nz, 0, 8);
                memset(left, 0, 8);
                if (m->mode != B_PRED) nz[8] = left[8] = 0;
            } else {
                code_macro(e, w, m, e->levels + 400 * ((size_t)y * e->f.mw + x), nz, left);
            }
        }
    }
    put_number(w, 0, 24);
}

int aim_vp8_encode(const uint8_t *rgba, uint32_t w, uint32_t h, int quality, aim_buf *b) {
    static const int DELTA[5] = {0, 0, 0, 0, 0};
    static const uint8_t BIAS[3][2] = {{96, 110}, {96, 108}, {110, 115}}; /* of 256: less than a half, small levels cost bits */
    venc *const e = (venc *)aim_calloc(sizeof *e);
    bwriter head, tail;
    const int index = VP8_QI[quality];
    int rc = AIMG_ERR_NOMEM, i, k, l, level = 0;
    uint64_t count;
    if (!e) return rc;
    memset(&head, 0, sizeof head);
    memset(&tail, 0, sizeof tail);
    if (make_frame(&e->s, w, h) || make_frame(&e->f, w, h)) goto done;
    count = (uint64_t)e->f.mw * e->f.mh;
    if (!(e->mb = (macro *)aim_array(count, sizeof *e->mb, 1)) || !(e->levels = (int16_t *)aim_array(count, 400 * sizeof *e->levels, 0)) ||
        !(e->above = (uint8_t *)aim_array(13 * (uint64_t)e->f.mw, 1, 0)))
        goto done;
    import(e, rgba, w, h);
    for (i = 0; i < 257; i++) e->bits[i] = (uint16_t)(i ? (8u << 8) - ((aim_log2((uint32_t)i) + 128) >> 8) : 2048);
    set_steps(e->q, index, DELTA);
    for (i = 0; i < 3; i++)
        for (k = 0; k < 2; k++) {
            e->inv[i][k] = (1u << 17) / (uint32_t)e->q[i][k];
            e->bias[i][k] = (uint32_t)BIAS[i][k] << 9;
        }
    k = (e->q[0][0] + 15 * e->q[0][1] + 8) >> 4;
    e->lambda = (3 * k * k + 64) >> 7;
    if (e->lambda < 1) e->lambda = 1;
    for (i = 0; i < 10; i++)
        for (k = 0; k < 10; k++)
            for (l = 0; l < 10; l++) {
                uint8_t node[9], way[9];
                int n = mode_path(l, node, way);
                uint32_t c = 0;
                while (n--) c += COST(e, way[n], BMODE_PROB[90 * i + 9 * k + node[n]]);
                e->mode4[i][k][l] = (uint16_t)c;
            }
    memcpy(e->prob, COEF_PROB, 1056);
    for (e->small = 0; e->small < 2; e->small++) {
        for (i = 0; i < 2; i++) { /* the second round knows what tokens cost in this picture */
            set_costs(e);
            e->tries = i ? 4 : 2;
            decide(e);
            best_probs(e);
        }
        if (!e->small) level = best_level(e, e->q[0][1] > 252 ? 63 : e->q[0][1] / 4, &rc);
        else rc = AIMG_OK;
        if (rc) goto done;
        head.b.n = 0;
        head.low = 0, head.range = 254, head.n = -8;
        write_first(e, &head, index, level);
        if ((rc = head.b.rc) != 0) goto done;
        if (head.b.n < 1u << 19) break;
        rc = AIMG_ERR_LIMIT; /* its size has 19 bits: again, with fewer modes */
    }
    if (rc) goto done;
    tail.range = 254, tail.n = -8;
    write_tokens(e, &tail);
    if ((rc = tail.b.rc) != 0) goto done;
    aim_putle(b, (uint32_t)head.b.n << 5 | 16, 3);
    aim_put(b, "\x9d\x01\x2a", 3);
    aim_putle(b, w, 2);
    aim_putle(b, h, 2);
    aim_put(b, head.b.p, head.b.n);
    aim_put(b, tail.b.p, tail.b.n);
    rc = b->rc;
done:
    aim_free(head.b.p);
    aim_free(tail.b.p);
    aim_free(e->above);
    aim_free(e->levels);
    aim_free(e->mb);
    aim_free(e->f.mem);
    aim_free(e->s.mem);
    aim_free(e);
    return rc;
}
