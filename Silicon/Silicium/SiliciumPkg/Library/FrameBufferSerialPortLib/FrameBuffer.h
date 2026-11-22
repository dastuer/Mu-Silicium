#ifndef _FRAME_BUFFER_H_
#define _FRAME_BUFFER_H_

//
// Frame Buffer Details
//
#define FB_WIDTH     FixedPcdGet32 (PcdFrameBufferWidth)
#define FB_HEIGHT    FixedPcdGet32 (PcdFrameBufferHeight)
#define FB_BPP      (FixedPcdGet8  (PcdFrameBufferColorDepth) / 8)
#define FB_DELAY_US  FixedPcdGet32 (PcdFrameBufferDelay)

//
// First text row starts this many pixels down from the top of the panel.
// The punch-hole camera and the rounded corners sit in the first ~100px on
// this device, so text drawn at y=0 is physically covered by the camera.
// Kept in pixels rather than character rows so it does not drift when the
// font scale changes with resolution.
//
#define FB_TOP_OFFSET_PX  120

//
// Multiplier on the resolution-derived font scale.
//
// GetFontScale() picks the scale that made sense for a 720p-ish panel
// (shorter dimension / 426), which on a 1080-wide screen yields 2: a 12x24
// glyph, legible only at arm's length in a photo. Doubling it gives 24x48,
// which still leaves 45 characters per line and 47 rows on this panel.
//
#define FB_FONT_SCALE_MULT  2

//
// Frame Buffer Position
//
typedef struct {
  UINT32 XPos;
  UINT32 YPos;
} EFI_FRAME_BUFFER_POSITION;

#endif /* _FRAME_BUFFER_H_ */
