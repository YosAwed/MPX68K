// ---------------------------------------------------------------------------------------
//  IRQH.C - IRQ Handler (架空のデバイスにょ)
// ---------------------------------------------------------------------------------------

#include "common.h"
#include "../m68000/m68000.h"
#include "irqh.h"
#include <stdio.h>
#include <stdlib.h>

// Disabled by default — see mem_wrap.c for the same reason. Re-enable with
// -DMPX68K_ENABLE_RUNTIME_FILE_LOGS=1 if you need IRQ ack tracing.
#ifndef MPX68K_ENABLE_RUNTIME_FILE_LOGS
#define MPX68K_ENABLE_RUNTIME_FILE_LOGS 0
#endif

#if MPX68K_ENABLE_RUNTIME_FILE_LOGS
static int s_irqh_log_count = 0;
static void IRQH_LogText(const char* text)
{
#ifdef __APPLE__
	const char* home = getenv("HOME");
	char path[512];
	FILE* fp;
	if (!home || home[0] == '\0') {
		return;
	}
	snprintf(path, sizeof(path), "%s/Documents/MPX68K/_scsi_iocs.txt", home);
	fp = fopen(path, "a");
	if (!fp) {
		return;
	}
	fprintf(fp, "%s\n", text);
	fclose(fp);
#else
	(void)text;
#endif
}
#endif /* MPX68K_ENABLE_RUNTIME_FILE_LOGS */

#if defined (HAVE_CYCLONE)
extern struct Cyclone m68k;
#endif
typedef int FASTCALL IRQHandler(int level);

	BYTE	IRQH_IRQ[8];
	void	*IRQH_CallBack[8];

// -----------------------------------------------------------------------
//   初期化
// -----------------------------------------------------------------------
void IRQH_Init(void)
{
	ZeroMemory(IRQH_IRQ, 8);
}


// -----------------------------------------------------------------------
//   デフォルトのベクタを返す（これが起こったら変だお）
// -----------------------------------------------------------------------
DWORD FASTCALL IRQH_DefaultVector(BYTE irq)
{
	IRQH_IRQCallBack(irq);
	return -1;
}


// -----------------------------------------------------------------------
//   他の割り込みのチェック
//   各デバイスのベクタを返すルーチンから呼ばれます
// -----------------------------------------------------------------------
void IRQH_IRQCallBack(BYTE irq)
{
#if 0
	int i;
	IRQH_IRQ[irq] = 0;
	m68000_set_irq_line(0, 0);
	for (i=7; i>0; i--)
	{
		if (IRQH_IRQ[i])
		{
			C68k_Set_IRQ_Callback(&C68K, IRQH_CallBack[i]);
			C68k_Set_IRQ(&C68K, i); // xxx 
			if ( C68K.ICount) {					// 多重割り込み時（CARAT）
				m68000_ICountBk += C68K.ICount;		// 強制的に割り込みチェックをさせる
				C68K.ICount = 0;				// 苦肉の策 ^^;
			}
			break;
		}
	}
#endif
	IRQH_IRQ[irq&7] = 0;
int i;

#if defined (HAVE_CYCLONE)
	m68k.irq =0;
#elif defined(HAVE_C68K) || defined(HAVE_MUSASHI)
	m68000_set_irq_line(0, 0);
#endif /* HAVE_C68K */

	for (i=7; i>0; i--)
	{
	    if (IRQH_IRQ[i])
	    {
#if defined (HAVE_CYCLONE)
			m68k.irq = i;
#elif defined(HAVE_C68K) || defined(HAVE_MUSASHI)
			m68000_set_irq_line(i, 0);
#endif /* HAVE_C68K */
		return;
	    }
	}
}

// -----------------------------------------------------------------------
//   割り込み発生
// -----------------------------------------------------------------------
void IRQH_Int(BYTE irq, void* handler)
{
#if 0
    int i;
	IRQH_IRQ[irq] = 1;
	if (handler==NULL)
		IRQH_CallBack[irq] = &IRQH_DefaultVector;
	else
		IRQH_CallBack[irq] = handler;
	for (i=7; i>0; i--)
	{
		if (IRQH_IRQ[i])
		{
                        C68k_Set_IRQ_Callback(&C68K, IRQH_CallBack[i]);
                        C68k_Set_IRQ(&C68K, i, HOLD_LINE); //xxx
			if ( C68K.ICount ) {					// 多重割り込み時（CARAT）
				m68000_ICountBk += C68K.ICount;		// 強制的に割り込みチェックをさせる
				C68K.ICount = 0;				// 苦肉の策 ^^;
			}
			return;
		}
	}
#endif
#if 1
	int i;
	IRQH_IRQ[irq&7] = 1;
	if (handler==NULL)
	    IRQH_CallBack[irq&7] = &IRQH_DefaultVector;
	else
	    IRQH_CallBack[irq&7] = handler;
	for (i=7; i>0; i--)
	{
	    if (IRQH_IRQ[i])
	    {
#if defined (HAVE_CYCLONE)

	        m68k.irq = i;
#elif defined(HAVE_C68K) || defined(HAVE_MUSASHI)
	        m68000_set_irq_line(i, 0);
#endif /* HAVE_C68K */
	        return;
	    }
	}
#endif
#if 0
	int i;
	IRQH_IRQ[irq&7] = 1;
	if (handler==NULL)
	    IRQH_CallBack[irq&7] = &IRQH_DefaultVector;
	else
	    IRQH_CallBack[irq&7] = handler;
	C68k_Set_IRQ(&C68K, irq&7);
#endif
}

signed int  my_irqh_callback(signed int  level)
{
#if 0
    int i;
    int vect = -1;
    for (i=7; i>0; i--)
    {
	if (IRQH_IRQ[i])
	{
	    IRQH_IRQ[level&7] = 0;
	    IRQHandler *func = IRQH_CallBack[i];
	    vect = (func)(level&7);
	    break;
	}
    }
#endif

    int i;
    IRQHandler *func = IRQH_CallBack[level&7];
    int vect = (func)(level&7);
#if MPX68K_ENABLE_RUNTIME_FILE_LOGS
    if (s_irqh_log_count < 256) {
		DWORD pc = m68000_get_reg(M68K_PC) & 0x00ffffffU;
		if (pc < 0x00010000U || vect < 24 || vect > 31) {
			DWORD sr = m68000_get_reg(M68K_SR) & 0xffffU;
			DWORD a7 = m68000_get_reg(M68K_A7) & 0x00ffffffU;
			char linebuf[176];
			snprintf(linebuf, sizeof(linebuf),
			         "IRQH_ACK line=%d vect=%d pc=$%08X sr=$%04X a7=%08X",
			         (int)(level & 7),
			         vect,
			         (unsigned int)pc,
			         (unsigned int)sr,
			         (unsigned int)a7);
			IRQH_LogText(linebuf);
			s_irqh_log_count++;
		}
    }
#endif
    //p6logd("irq vect = %x line = %d\n", vect, level);

    for (i=7; i>0; i--)
    {
		if (IRQH_IRQ[i])
		{
#if defined (HAVE_CYCLONE)
			m68k.irq = i;
#elif defined(HAVE_C68K) || defined(HAVE_MUSASHI)
	        m68000_set_irq_line(i, 0);
#endif /* HAVE_C68K */
			break;
		}
    }

    return (signed int )vect;
}
