#ifndef winx68k_wincore_h
#define winx68k_wincore_h

#include "common.h"

#ifdef RFMDRV
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

extern int rfd_sock;
#endif

#define vline HOGEvline // workaround for redefinition of 'vline'

#define		SCREEN_WIDTH		768
#define		SCREEN_HEIGHT		512

#define		FULLSCREEN_WIDTH	768
#define		FULLSCREEN_HEIGHT	512
#define		FULLSCREEN_POSX		((FULLSCREEN_WIDTH - SCREEN_WIDTH) / 2)
#define		FULLSCREEN_POSY		((FULLSCREEN_HEIGHT - SCREEN_HEIGHT) / 2)

#define TOSTR(s) #s
#define _TOSTR(s) TOSTR(s)
#define PX68KVERSTR _TOSTR(PX68K_VERSION)

extern	BYTE*	FONT;

extern	WORD	VLINE_TOTAL;
extern	DWORD	VLINE;
extern	DWORD	vline;
// Nominal-10MHz CPU cycles elapsed within the current raster, reset at each
// hsync -- the horizontal counterpart of vline, in the same units as
// HSYNC_CLK. Advances at CPU-slice granularity, so the final slice can carry
// it past HSYNC_CLK before the next hsync resets it. Consumers must treat an
// overrun as being past the end of the raster; do not wrap it with modulo.
extern	int	hclk_line;

extern	char	winx68k_dir[MAX_PATH];
extern	char	winx68k_ini[MAX_PATH];
extern	int	BIOS030Flag;
extern	BYTE	FrameChanged;

extern const BYTE PrgTitle[];

#if defined(ANDROID) || TARGET_OS_IPHONE
extern int realdisp_w, realdisp_h;
#endif

int WinX68k_Reset(void);
int X68000_GetStorageBusMode(void);
int X68000_SCSI_IsMounted(int host, int id);
int X68000_SCSIU_Connect(void);
void X68000_SCSIU_Disconnect(void);
int X68000_SCSIU_IsConnected(void);
const char* X68000_SCSIU_GetStatus(void);

#ifndef	winx68k_gtkwarpper_h
#define	winx68k_gtkwarpper_h

#include <unistd.h>
#include <signal.h>


BOOL is_installed_idle_process(void);
void install_idle_process(void);
void uninstall_idle_process(void);

#define	NELEMENTS(array)	((int)(sizeof(array) / sizeof(array[0])))

#endif //winx68k_gtkwarpper_h

#endif //winx68k_wincore_h
