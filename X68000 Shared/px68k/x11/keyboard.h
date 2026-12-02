#ifndef _winx68k_keyboard
#define _winx68k_keyboard

#include "common.h"

#define KeyBufSize 128

extern	BYTE	KeyBuf[KeyBufSize];
extern	BYTE	KeyBufWP;
extern	BYTE	KeyBufRP;
extern	BYTE	KeyTable[512];
extern	BYTE	KeyTableMaster[512];
extern	BYTE	KeyEnable;
extern	BYTE	KeyIntFlag;

struct keyboard_key {
	int x;
	int y;
	int w;
	int h;
	char *s;
	unsigned char c;
};

extern struct keyboard_key kbd_key[];
extern int  kbd_kx, kbd_ky;
extern int kbd_x, kbd_y, kbd_w, kbd_h;

void Keyboard_Init(void);
void Keyboard_KeyDown(DWORD vkcode);
void Keyboard_KeyUp(DWORD vkcode);
void Keyboard_ReleaseHostKeys(void);
void Keyboard_ReceiveCommand(BYTE command);
// Machine reset: forget held keys without sending breaks.
void Keyboard_ResetKeys(void);
// Increments on every Keyboard_ResetKeys call.
unsigned int Keyboard_GetResetCount(void);
// After a reset, hold a key for ticks Keyboard_Int calls, repeating its make code.
void Keyboard_HoldKeyAfterReset(BYTE code, int ticks);
// Nonzero while OPT.1 is held through a reset ("Reset with OPT.1 Held").
int Keyboard_IsOPT1HeldThroughReset(void);
// Active-high LED bits: Kana, Roman, Code, CAPS, INS, Hiragana, Zenkaku.
BYTE Keyboard_GetLEDState(void);
void Keyboard_Int(void);
void send_keycode(BYTE code, int flag);
// Send a raw X68000 scan code (0x01-0x7f), bypassing KeyTable.
void Keyboard_SendScanCode(BYTE code, int down);
// 1 while the last code sent for this scan code was a make (key down).
int Keyboard_IsScanCodePressed(BYTE code);
int Keyboard_get_key_ptr(int x, int y);
void Keyboard_skbd(void);
int Keyboard_IsSwKeyboard(void);
void Keyboard_ToggleSkbd(void);

#endif //_winx68k_keyboard
