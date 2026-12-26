/************************************************/
#pragma once
/************************************************/
#include <stdint.h>
/************************************************/

#define AD4_ERROR_NONE             0
#define AD4_ERROR_NOMEM          (-1)
#define AD4_ERROR_BUFFER_FULL    (-2)
#define AD4_ERROR_BUFFER_EMPTY   (-3)
#define AD4_ERROR_OVERFLOW_16BIT (-4)

//! While there isn't any technical reason to
//! separate the audio into frames, this does
//! simplify things for volume compression.
//! Must be an even number!
#define AD4_FRAME_SIZE 8

/************************************************/

typedef struct AD4e_Frame_t {
	 int16_t Input[AD4_FRAME_SIZE];
	 int32_t Output[AD4_FRAME_SIZE];
	 int32_t zM1, zM2;
	 int32_t Quant;
	uint8_t  Data[AD4_FRAME_SIZE/2];
	double   VolNp;
	double   BaselineVolNp;
	struct AD4e_Frame_t *Prev, *Next;
} AD4e_Frame_t;

typedef struct AD4e_FrameList_t {
	AD4e_Frame_t *Head, *Tail;
} AD4e_FrameList_t;

typedef struct AD4e_State_t {
	double MinDeltaVolNp;
	double MaxDeltaVolNp;
	double MaxCompression_dB;
	AD4e_FrameList_t FrameQueue; //! Head = Oldest (already flushed), Tail = Newest
	AD4e_FrameList_t EmptyFrameList;
	AD4e_Frame_t    *Frames;
} AD4e_State_t;

/************************************************/

//! Open encoder context
//! Suggested values:
//!  * 1000ms lookahead
//!  * 5ms/dB attack
//!  * 100ms/dB release
int AD4e_Open(
	AD4e_State_t *State,
	uint32_t RateHz,
	uint32_t LookaheadMsec,
	double   CompAttack_ms_dB,
	double   CompRelease_ms_dB
);

//! Close encoder context
void AD4e_Close(AD4e_State_t *State);

//! Send frame of input data for encoding
int AD4e_SendFrame(AD4e_State_t *State, const int16_t *Data, double Gain_dB);

//! Receive frame of encoded data
int AD4e_ReceiveFrame(AD4e_State_t *State, const AD4e_Frame_t **FramePtr);

/************************************************/
