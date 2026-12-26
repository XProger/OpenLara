#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "AD4e.h"

//! Uncomment to create Debug.sw as decoded output (signed PCM16)
//#define DUMP_OUTPUT

#ifdef DUMP_OUTPUT
static void DumpFrameOutput(const AD4e_Frame_t *Frame, FILE *File) {
	if(!File) return;
	int n;
	for(n=0;n<AD4_FRAME_SIZE;n++) {
		int32_t x = Frame->Output[n];
		//if(x < -32768) x = -32768;
		//if(x > +32767) x = +32767;
		int16_t x16 = (int16_t)x;
		fwrite(&x16, 1, sizeof(x16), File);
	}
}
#endif

int main(int argc, const char *argv[]) {
	if(argc < 3 || argc > 8) {
		printf(
			"Usage:\n"
			" ad4 In.raw Out.ad4 [RateHz LookaheadMs Attack_ms/dB Release_ms/dB Gain_dB]\n"
			"Input.raw must be mono signed PCM16.\n"
		);
		return 1;
	}

	FILE *InFile = fopen(argv[1], "rb");
	if(!InFile) { printf("Couldn't open input file.\n"); goto Error_InFile; }
	FILE *OutFile = fopen(argv[2], "wb");
	if(!OutFile) { printf("Couldn't open output file.\n"); goto Error_OutFile; }
	uint32_t RateHz        = 44100; if(argc >= 4) RateHz        = (uint32_t)atoi(argv[3]);
	uint32_t LookaheadMs   =  1000; if(argc >= 5) LookaheadMs   = (uint32_t)atoi(argv[4]);
	double   Attack_ms_dB  =   5.0; if(argc >= 6) Attack_ms_dB  =           atof(argv[5]);
	double   Release_ms_dB = 100.0; if(argc >= 7) Release_ms_dB =           atof(argv[6]);
	double   Gain_dB       =   0.0; if(argc >= 8) Gain_dB       =           atof(argv[7]);

	size_t nSamples; {
		fseek(InFile, 0, SEEK_END);
		nSamples = ftell(InFile) / sizeof(int16_t);
		rewind(InFile);
	}

	AD4e_State_t AD4State; AD4e_Open(&AD4State, RateHz, LookaheadMs, Attack_ms_dB, Release_ms_dB);
	size_t Frame, nFrames = (nSamples + AD4_FRAME_SIZE-1) / AD4_FRAME_SIZE;
	size_t nOverflowFrames = 0;
#ifdef DUMP_OUTPUT
	FILE *DumpFile = fopen("Debug.sw", "wb");
#endif
	for(Frame=0;Frame<nFrames;Frame++) {
		int16_t Buffer[AD4_FRAME_SIZE];
		size_t nRead = fread(Buffer, sizeof(int16_t), AD4_FRAME_SIZE, InFile);
		while(nRead < AD4_FRAME_SIZE) Buffer[nRead++] = 0;

		for(;;) {
			int Result = AD4e_SendFrame(&AD4State, Buffer, Gain_dB);
			if(Result == AD4_ERROR_BUFFER_FULL) {
				const AD4e_Frame_t *FrameData;
				AD4e_ReceiveFrame(&AD4State, &FrameData);
				fwrite(FrameData->Data, 1, sizeof(FrameData->Data), OutFile);
#ifdef DUMP_OUTPUT
				DumpFrameOutput(FrameData, DumpFile);
#endif
				continue;
			}
			if(Result == AD4_ERROR_OVERFLOW_16BIT) nOverflowFrames++;
			break;
		}
	}

	//! Drain buffer
	const AD4e_Frame_t *FrameData;
	while(AD4e_ReceiveFrame(&AD4State, &FrameData) != AD4_ERROR_BUFFER_EMPTY) {
		fwrite(FrameData->Data, 1, sizeof(FrameData->Data), OutFile);
#ifdef DUMP_OUTPUT
		DumpFrameOutput(FrameData, DumpFile);
#endif
	}
	AD4e_Close(&AD4State);
#ifdef DUMP_OUTPUT
	fclose(DumpFile);
#endif

	if(AD4State.MaxCompression_dB > 0.0) printf("Peak gain compensation: %.2f dB\n", -AD4State.MaxCompression_dB);
	if(nOverflowFrames) printf("Overflowing frames: %u\n", (uint32_t)nOverflowFrames);

	fclose(OutFile);
Error_OutFile:
	fclose(InFile);
Error_InFile:
	return 0;
}
