//
//  Use this file to import your target's public headers that you would like to expose to Swift.
//
#include "../../SC55/SC55Bridge.h"

void X68000_Init( const long samplingrate);
void X68000_Update(const long clockMHz, const long vsync );
void X68000_LoadFDD( const long drive, const char* filename );
int X68000_LoadHDD( const long slot, const char* filename );
int X68000_HDDFindOwningSlot( const long excludeSlot, const char* filename );
unsigned char* X68000_AllocHDDStagingBuffer( const long size );
void X68000_FreeHDDStagingBuffer( unsigned char* buffer );
int X68000_CommitHDDImage( const long slot, unsigned char* stagedBuffer, const long size, const char* filename,
                           int hasIdentity, unsigned long long dev, unsigned long long ino );
unsigned char* X68000_GetHDDImageBufferPointer( const long slot, const long size );
unsigned char* X68000_GetDiskImageBufferPointer( const long drive, const long size );
void X68000_Reset();
void X68000_Quit();
void X68000_GetImage( unsigned char* data );

// Frame snapshot API. Mirrors px68k/x11/scrbuf.h (X68FrameInfo layout and
// the two functions) because the bridging header cannot resolve common.h;
// keep both in sync.
typedef struct {
    const unsigned short *buffer;   // SCRBUF_STRIDE-word rows, RGB565
    int          width;             // rendered dots per row
    int          height;            // rendered rows
    int          stride_words;      // words from one row to the next
    int          scan_mode;         // CrtcScanMode the renderer applied
    int          field_parity;      // parity of the most recently rendered field
    double       refresh_hz;        // field rate implied by CRTC registers
    int          timing_valid;      // CrtcTiming.valid for the registers
    unsigned int generation;        // bumped on every geometry change
} X68FrameInfo;
void X68000_GetFrameInfo(X68FrameInfo *out);
int X68000_GetImageInto(unsigned char* data, unsigned long capacityBytes);

const int X68000_IsFrameDirty(void);
void X68000_AudioCallBack(void* buffer, const unsigned int sample);
void X68000_Key_Down( unsigned int vkcode );
void X68000_Key_Up( unsigned int vkcode );
// Raw X68000 scan codes (0x01-0x7f) for the software keyboard. The pressed
// state covers every key sent to the guest, host keyboard included.
void X68000_Key_SendScanCode( unsigned int scancode, int down );
int X68000_Key_IsScanCodePressed( unsigned int scancode );
void X68000_Key_ReleaseHostKeys(void);
unsigned int X68000_Key_GetLEDState(void);
// Changes whenever a machine reset drops all held keys.
unsigned int X68000_Key_GetResetCount(void);
// Reset with a key held (e.g. 0x72 OPT.1) for about three seconds.
void X68000_ResetHoldingKey( unsigned int scancode );
const int X68000_GetScreenWidth();
const int X68000_GetScreenHeight();

void X68000_Mouse_Set( float x, float y, long button );
void X68000_Mouse_SetDirect( float x, float y, long button );
void X68000_Mouse_StartCapture(int flag);
void X68000_Mouse_Event(int param, float dx, float dy);
void X68000_Mouse_ResetState(void);
void X68000_Mouse_SetAbsolute(float x, float y);
void X68000_Mouse_SetDoubleClickInProgress(int flag);

unsigned char* X68000_GetSRAMPointer();
// Call after replacing SRAM[] (loading SRAM.DAT) and before the machine runs:
// a blank SRAM then gets the size in SRAM[] (or all memory) instead of 1MB.
void X68000_SRAM_PowerOn(void);
// Main memory: installed size, and the size setting in SRAM ($ED0008) that
// Human68k uses and SWITCH.X changes. Read it when showing the menu; a new
// size takes effect at the next boot.
unsigned int X68000_GetInstalledMemorySize(void);
unsigned int X68000_GetSRAMMemorySize(void);
void X68000_SetSRAMMemorySize(unsigned int bytes);
unsigned char* X68000_GetCGROMPointer(); // added by Awed 2023/10/7
unsigned char* X68000_GetIPLROMPointer(); // added by Awed 2023/10/7
unsigned char* X68000_GetSCSIIPLPointer();
unsigned char* X68000_GetSASI_IPLROMPointer();
unsigned char* X68000_GetExtIPLROMPointer();
void X68000_ClearExtIPLROM();


void X68000_Joystick_Set( unsigned char num, unsigned char data);

void X68000_EjectFDD( const long drive );
const int X68000_IsFDDReady( const long drive );
const int X68000_IsFDDMounted(const long drive);
const int X68000_IsFDDWriteProtected(const long drive);
const int X68000_IsFDDImageReadOnly(const long drive);
void X68000_SetFDDWriteProtect(const long drive, const int protect);
const int X68000_IsGuestPoweredOff(void);
void X68000_SetSpeed(const double ratio);
const char* X68000_GetFDDFilename( const long drive );

void X68000_EjectHDD( const long slot );
const int X68000_IsHDDReady( const long slot );
const char* X68000_GetHDDFilename( const long slot );
int X68000_SaveHDD(void);
int X68000_SaveHDDSlot( const long slot );
const int X68000_IsHDDDirty( const long slot );

int X68000_GetStorageBusMode();
void X68000_SetStorageBusMode(int mode);
int X68000_SCSI_IsMounted(int host, int id);
const char* X68000_SCSI_GetImagePath(int host, int id);
int X68000_SCSI_Mount(int host, int id, const char* path, int flags);
int X68000_SCSI_Eject(int host, int id);
int X68000_SCSI_EjectDiscard(int host, int id);
int X68000_SCSIU_Connect(void);
void X68000_SCSIU_Disconnect(void);
int X68000_SCSIU_IsConnected(void);
const char* X68000_SCSIU_GetStatus(void);
int FUK_Probe(void);
int FUK_Connect(void);
void FUK_Disconnect(void);
int FUK_IsActive(void);
const char* FUK_GetStatus(void);
int WINDRV_SetFolder(const char* path);
void WINDRV_ClearFolder(void);
int WINDRV_IsActive(void);
void WINDRV_SetWritable(int writable);
void Memory_SetSCSIMode(void);
void Memory_ClearSCSIMode(void);

const long X68000_GetMIDIBufferSize();
unsigned char* X68000_GetMIDIBuffer();

// PPI (JoyportU) functions
void PPI_SetJoyportUMode(int mode);
int PPI_GetJoyportUMode(void);

// SCC compatibility toggle (original px68k mouse behavior)
void SCC_SetCompatMode(int enable);
int SCC_GetCompatMode(void);

// RS-232C link to another emulator (cross cable); see scc.h
void SCC_LinkSetConnected(int connected);
void SCC_LinkFeed(const unsigned char *data, int len);
int SCC_LinkDrain(unsigned char *buf, int max);
void SCC_LinkSetTxNotify(void (*notify)(void));
int SCC_LinkGetInfo(int item);
enum SCCLinkInfo {   // keep in step with scc.h
    SCC_LINK_INFO_ONLINE = 0,
    SCC_LINK_INFO_BAUD,
    SCC_LINK_INFO_FORMAT,
    SCC_LINK_INFO_PEER_BAUD,
    SCC_LINK_INFO_PEER_FORMAT,
    SCC_LINK_INFO_LINES,
    SCC_LINK_INFO_PEER_LINES,
    SCC_LINK_INFO_TX_CHARS,
    SCC_LINK_INFO_RX_CHARS,
    SCC_LINK_INFO_MISMATCHES
};

// SASI mode: update desired RAM size from current SRAM (call after saveSRAM)
void WinX68k_UpdateSASIRamSize(void);

// Machine Monitor
typedef struct {
    unsigned int d[8];
    unsigned int a[8];
    unsigned int pc;
    unsigned int sr;
} X68000MonitorCPUState;

void X68000_Monitor_SetPaused(int paused);
int  X68000_Monitor_IsPaused(void);
unsigned char  X68000_Monitor_ReadB(unsigned int addr);
unsigned short X68000_Monitor_ReadW(unsigned int addr);
unsigned int   X68000_Monitor_ReadD(unsigned int addr);
void X68000_Monitor_WriteB(unsigned int addr, unsigned char val);
void X68000_Monitor_WriteW(unsigned int addr, unsigned short val);
void X68000_Monitor_WriteD(unsigned int addr, unsigned int val);
void X68000_Monitor_GetCPUState(X68000MonitorCPUState* s);
void X68000_Monitor_SetDReg(int n, unsigned int val);
void X68000_Monitor_SetAReg(int n, unsigned int val);
void X68000_Monitor_SetPC(unsigned int val);
void X68000_Monitor_SetSR(unsigned int val);
void X68000_Monitor_GetHardwareState(int section, char* out, int outSize);

// Machine Monitor UNIX socket server (X68000 Shared/px68k/x11/winx68k.cpp)
// Enabled at runtime when UserDefaults key "monitorSocketEnabled" is true.
void MonitorSocket_Start(void);
void MonitorSocket_Stop(void);
