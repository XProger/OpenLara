/************************************************/
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include "AD4e.h"
/************************************************/

//! Decibel<->Neper conversion
//! dB -> Np = x_dB * (Log[10]/20).Np/dB
#define NP_PER_DB 0.1151292546497023
#define DB_PER_NP 8.685889638065037

//! Bias for VolAdjNp during gain compensation.
//! The idea is that if we adjust to /just/ avoid
//! clipping, we may still end up overflowing from
//! rounding errors. Therefore, we add a bias such
//! that we end up below the target instead. This
//! bias grows linearly for every failed attempt.
#define VOLADJ_BIAS_NP (0.1 * NP_PER_DB)

//! Sanity limit on lookahead frames
//! Note that lookahead isn't used for distortion shaping,
//! and is only for the purposes of avoiding saturation!
#define MAX_LOOKAHEAD_FRAMES 65536

//! Maximum re-encoding attempts before giving up on avoiding clipping
#define MAX_ENCODE_ATTEMPTS 32

//! Placeholder VolNp for frame -1
//! This is used to set the initial gain
#define VOLNP_INIT (-1.0e20)

/************************************************/

static AD4e_Frame_t *FrameLL_PopHead(AD4e_FrameList_t *List) {
	AD4e_Frame_t *Head = List->Head;
	if(!Head) return NULL;

	AD4e_Frame_t *Next = Head->Next;
	List->Head = Next;
	if(Next) Next->Prev = NULL;
	else List->Tail = NULL;

	return Head;
}

static void FrameLL_PushTail(AD4e_Frame_t *Frame, AD4e_FrameList_t *List) {
	AD4e_Frame_t *Prev = List->Tail;

	Frame->Prev = Prev;
	Frame->Next = NULL;

	if(Prev) Prev->Next = Frame;
	else List->Head = Frame;
	List->Tail = Frame;
}

/************************************************/

//! Encode frame and return volume adjustment to avoid clipping
static double AD44_TryEncodeFrame(AD4e_Frame_t *Frame) {
	//! Get the volume at the end of the last block, and the end of this one
	//! This is what lets use "hijack" the initial gain
	double PrevVolNp = Frame->Prev->VolNp;
	double ThisVolNp = Frame->VolNp;
	if(PrevVolNp == VOLNP_INIT) PrevVolNp = ThisVolNp;

	//! Now actually begin encoding
	uint32_t n;
	 int32_t zM1    = Frame->zM1;
	 int32_t zM2    = Frame->zM2;
	 int32_t Quant  = Frame->Quant;
	 int32_t Output = Frame->Output[0];
	 int32_t MinLevel = 0;
	 int32_t MaxLevel = 0;
	double   Vol    = exp(PrevVolNp);
	double   VolMul = exp((ThisVolNp - PrevVolNp) / AD4_FRAME_SIZE);
	for(n=0;n<AD4_FRAME_SIZE;n++) {
		//! Get input, compute prediction, and quantize residue
		//! Note that we minimize error of Output rather than Y, which implies
		//! applying the post-filter in the analysis equation to get the residue.
		//! Also note that R must round towards +infinity to avoid limit cycles!
		//! More specifically, if we can't stabilize the signal, we at least
		//! want to stabilize on one side of the axis. It's not possible to be
		//! stable on the negative side due to the feedback terms, so we must
		//! stay on the positive side, which requires rounding up.
		int32_t X = (int32_t)((double)Frame->Input[n] * Vol);
		int32_t P = zM1 - zM2;
		int32_t R = X - (P + Output - (Output >> 3));
			R = (R / Quant) + ((R % Quant) > 0);
			R = (R < -8) ? (-8) : R;
			R = (R > +7) ? (+7) : R;

		//! Construct filtered output and get final output value
		//! Post-filter: Hpost(z) = 1 / Hpre(z) = 1 / (1 - (7/8)z^-1)
		int32_t Y = P + R*Quant;
		Output -= (Output >> 3);
		Output += Y;
		Frame->Output[n] = Output;
		if(Output < MinLevel) MinLevel = Output;
		if(Output > MaxLevel) MaxLevel = Output;

		//! Update taps and push residue to frame
		zM2  = zM1;
		zM1  = Y;
		Vol *= VolMul;
		Frame->Data[n/2] = (Frame->Data[n/2] >> 4) | (((uint8_t)(R+8)^8) << 4);

		//! Adapt quantizer
		//! Rounding up means that Quant can never collapse to 0
		int32_t Adapt  = 2*R;
			Adapt  = (Adapt < 0) ? (-Adapt) : Adapt;
			Adapt += 27;
		Quant = (Quant * Adapt + 31) >> 5;
	}
	Frame->zM1   = zM1;
	Frame->zM2   = zM2;
	Frame->Quant = Quant;
	if(MinLevel >= -32768 && MaxLevel <= +32767) return 0.0;

	//! We're out of range, so find the volume adjustment that would correct things
	if(-MinLevel > MaxLevel) return log(-32768.0 / (double)MinLevel);
	else                     return log(+32767.0 / (double)MaxLevel);
}

/************************************************/

//! Open encoder context
int AD4e_Open(
	AD4e_State_t *State,
	uint32_t RateHz,
	uint32_t LookaheadMsec,
	double   CompAttack_ms_dB,
	double   CompRelease_ms_dB
) {
	//! Count frame slots to allocate
	//! Note that we allocate two extra frame slots:
	//!  * One slot holds the oldest, already-flushed frame
	//!  * One slot holds the latest, ready-to-process frame
	uint32_t nLookaheadFrames = 0;
	if(LookaheadMsec) {
		//! nLookaheadFrames = (Lookahead.msec * RateHz.samp/sec / (1000.ms/sec)) / (N.samp/frame)
		uint64_t nLookaheadFrames64 = ((uint64_t)RateHz * (uint64_t)LookaheadMsec - 1ull) / 1000ull / AD4_FRAME_SIZE + 1ull;
		if(nLookaheadFrames64 > MAX_LOOKAHEAD_FRAMES) {
			nLookaheadFrames64 = MAX_LOOKAHEAD_FRAMES;
		}
		nLookaheadFrames = (uint32_t)nLookaheadFrames64;
	}
	uint32_t nTotalFrames = 2 + nLookaheadFrames;

	//! DeltaVolNp is expressed as Nepers per frame:
	//!  ms/dB -> dB/frame = N.samp/frame / (RateHz.samp/sec / 1000ms/sec) / (x_ms/dB)
	double MsecPerFrame = AD4_FRAME_SIZE * 1000.0 / (double)RateHz;
	State->MinDeltaVolNp = -MsecPerFrame * NP_PER_DB / CompAttack_ms_dB;
	State->MaxDeltaVolNp =  MsecPerFrame * NP_PER_DB / CompRelease_ms_dB;

	//! Initialize frame lists and push frame slots to the empty list
	uint32_t n;
	AD4e_Frame_t *Frames = State->Frames = (AD4e_Frame_t*)malloc(sizeof(AD4e_Frame_t[nTotalFrames]));
	if(!Frames) return AD4_ERROR_NOMEM;
	State->MaxCompression_dB = 0.0;
	State->FrameQueue.Head = NULL;
	State->FrameQueue.Tail = NULL;
	State->EmptyFrameList.Head = NULL;
	State->EmptyFrameList.Tail = NULL;
	for(n=1;n<nTotalFrames;n++) FrameLL_PushTail(&Frames[n], &State->EmptyFrameList);

	//! Initialize predictor state for frame -1
	AD4e_Frame_t *Frame = &State->Frames[0];
	Frame->zM1   = 0;
	Frame->zM2   = 0;
	Frame->Quant = 0x0800;
	Frame->VolNp         = VOLNP_INIT;
	Frame->BaselineVolNp = VOLNP_INIT;
	FrameLL_PushTail(Frame, &State->FrameQueue);
	return AD4_ERROR_NONE;
}

/************************************************/

//! Close encoder context
void AD4e_Close(AD4e_State_t *State) {
	free(State->Frames);
}

/************************************************/

//! Send frame of input data for encoding
int AD4e_SendFrame(AD4e_State_t *State, const int16_t *Data, double Gain_dB) {
	AD4e_Frame_t *Frame = FrameLL_PopHead(&State->EmptyFrameList);
	if(!Frame) return AD4_ERROR_BUFFER_FULL;

	//! Copy frame samples
	int n;
	for(n=0;n<AD4_FRAME_SIZE;n++) Frame->Input[n] = Data[n];

	//! Try to set volume back to target, clamping by min/max deltaNp
	double ThisVolNp = Gain_dB * NP_PER_DB;
	double LastVolNp = State->FrameQueue.Tail->VolNp;
	if(LastVolNp == VOLNP_INIT) LastVolNp = ThisVolNp;
	double DeltaVolNp = ThisVolNp - LastVolNp;
	DeltaVolNp = (DeltaVolNp < State->MinDeltaVolNp) ? State->MinDeltaVolNp : DeltaVolNp;
	DeltaVolNp = (DeltaVolNp > State->MaxDeltaVolNp) ? State->MaxDeltaVolNp : DeltaVolNp;
	Frame->VolNp = LastVolNp + DeltaVolNp;
	Frame->BaselineVolNp = ThisVolNp;

	//! Insert to frame queue
	FrameLL_PushTail(Frame, &State->FrameQueue);

	//! Keep re-encoding until no clipping occurs
	int Result = AD4_ERROR_NONE;
	int nAttemptsRem = 0;
	double VolAdjBiasNp = 0;
	for(;;) {
		//! If we didn't fail the last frame, reset attempts
		if(nAttemptsRem == 0) {
			nAttemptsRem = MAX_ENCODE_ATTEMPTS;
			VolAdjBiasNp = 0.0;
		}

		//! Initialize predictor from the last frame's end state
		{
			AD4e_Frame_t *Prev = Frame->Prev;
			Frame->zM1   = Prev->zM1;
			Frame->zM2   = Prev->zM2;
			Frame->Quant = Prev->Quant;
			Frame->Output[0] = Prev->Output[AD4_FRAME_SIZE-1];
		}

		//! Encode frame and get required volume adjustments
		double VolAdjNp = AD44_TryEncodeFrame(Frame);
		if(VolAdjNp == 0.0 || --nAttemptsRem == 0) {
			//! If we still had adjustments, then we need clipping
			if(VolAdjNp != 0.0) Result = AD4_ERROR_OVERFLOW_16BIT;

			//! No adjustment needed or out of attempts - move to next frame
			nAttemptsRem = 0;
			Frame = Frame->Next;
			if(!Frame) break;
			else continue;
		}

		//! Increase compensation bias and apply it
		VolAdjBiasNp += VOLADJ_BIAS_NP;
		VolAdjNp     -= VolAdjBiasNp;

		//! Seek to the first frame we need to apply adjustments from
		uint32_t nFramesToCompensate = 1; {
			//! We try to limit the adjustment to MinDeltaVolNp
			//! per frame, but we may hit the oldest frame instead,
			//! in which case the adjustment can become harsher.
			//! Note that when we stop, we /always/ have a previous
			//! frame (the already-flushed oldest frame). So we
			//! must check that Prev->Prev != NULL here.
			double VolAdjRemNp = VolAdjNp;
			const AD4e_Frame_t *Prev = Frame->Prev;
			while(/*Prev && */Prev->Prev) {
				VolAdjRemNp -= State->MinDeltaVolNp;
				if(VolAdjRemNp >= 0.0) break;
				Prev = Prev->Prev;
				nFramesToCompensate++;
			}
		}

		//! Apply adjustment over the past frames, seeking back
		//! to the first frame we need to re-encode from
		double VolAdjDeltaNp = VolAdjNp / (double)nFramesToCompensate;
		for(;;) {
			Frame->VolNp += VolAdjNp;
			VolAdjNp -= VolAdjDeltaNp;
			if(--nFramesToCompensate == 0) break;
			Frame = Frame->Prev;
		}

		//! If we were able to modify past frames, then reset
		//! the attempts counter to start anew
		if(nFramesToCompensate > 1) nAttemptsRem = 0;
	}
	return Result;
}

/************************************************/

//! Receive frame of encoded data
int AD4e_ReceiveFrame(AD4e_State_t *State, const AD4e_Frame_t **FramePtr) {
	//! Make sure we have a frame after the oldest (already-flushed)
	if(!State->FrameQueue.Head->Next) return AD4_ERROR_BUFFER_EMPTY;

	//! Evict the oldest (already-flushed) frame and move to the empty list
	AD4e_Frame_t *Frame = FrameLL_PopHead(&State->FrameQueue);
	FrameLL_PushTail(Frame, &State->EmptyFrameList);

	//! Update compression statistics
	if(Frame->BaselineVolNp != VOLNP_INIT) {
		double MaxCompression_dB = (Frame->BaselineVolNp - Frame->VolNp) * DB_PER_NP;
		       MaxCompression_dB = (MaxCompression_dB > State->MaxCompression_dB) ? MaxCompression_dB : State->MaxCompression_dB;
		State->MaxCompression_dB = MaxCompression_dB;
	}

	//! Return the the frame that comes after, as this now
	//! becomes the new "already-flushed" frame
	*FramePtr = State->FrameQueue.Head;
	return AD4_ERROR_NONE;
}

/************************************************/
