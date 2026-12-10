| sasimultitest.s -- X68000 self-booting SASI multi-drive checker for MPX68K.
|
| Reads record 0 of HD0-HD15 through IOCS _B_READ ($46, PDA $80+n) and
| prints the IOCS result and the first 10 bytes of each record. Images made
| by mkimages.sh start with "SASI-HDn".
|
| The IPL ROM only sets up the SASI units counted in SRAM $ED005A, and only
| at reset, so the count is changed from here and takes effect after a
| reset: F sets it to 15, O puts it back to 1.
|
| Uses only IPLROM IOCS (_B_KEYINP $00, _B_KEYSNS $01, _CRTMOD $10,
| _B_PRINT $21, _B_LOCATE $23, _B_READ $46, _OS_CUROF $AF); no Human68k,
| no copyrighted content.
| Position independent; must fit in the 1024-byte boot sector.

        .text
        .global entry
entry:
        bra.s   start
        .ascii  "MPX68K SASITST"
        .even
start:
        moveq   #0x10,%d0               | _CRTMOD 16
        moveq   #16,%d1
        trap    #15
        move.l  #0xaf,%d0               | _OS_CUROF
        trap    #15

        moveq   #0,%d1
        moveq   #0,%d2
        lea     s_title(%pc),%a1
        bsr     printat
        moveq   #0,%d0
        move.b  0xed005a,%d0
        bsr     printhex2

        moveq   #0,%d6                  | unit
unitloop:
        moveq   #0,%d1
        move.l  %d6,%d2
        addq.l  #2,%d2
        lea     s_hd(%pc),%a1
        bsr     printat
        move.l  %d6,%d0
        bsr     printhex2
        lea     s_d0(%pc),%a1
        bsr     print

        movea.l #0x10000,%a1
        move.l  #0x20202020,(%a1)
        move.l  #0x20202020,4(%a1)
        move.w  #0x2020,8(%a1)
        move.l  %d6,%d1
        addi.l  #0x80,%d1
        lsl.l   #8,%d1
        moveq   #0,%d2
        move.l  #256,%d3
        moveq   #0x46,%d0               | _B_READ
        trap    #15
        bsr     printhex8

        lea     s_data(%pc),%a1
        bsr     print
        movea.l #0x10000,%a0
        lea     hexbuf(%pc),%a1
        moveq   #9,%d3
1:      move.b  (%a0)+,%d1
        cmpi.b  #0x20,%d1
        bcs.s   2f
        cmpi.b  #0x7e,%d1
        bls.s   3f
2:      moveq   #'.',%d1
3:      move.b  %d1,(%a1)+
        dbra    %d3,1b
        clr.b   (%a1)
        lea     hexbuf(%pc),%a1
        bsr     print

        addq.l  #1,%d6
        cmpi.l  #16,%d6
        bne     unitloop

        moveq   #0,%d1
        moveq   #19,%d2
        lea     s_help(%pc),%a1
        bsr     printat
keyloop:
        moveq   #0x01,%d0               | _B_KEYSNS
        trap    #15
        tst.l   %d0
        beq.s   keyloop
        moveq   #0x00,%d0               | _B_KEYINP
        trap    #15
        andi.b  #0xdf,%d0
        moveq   #15,%d7
        cmpi.b  #'F',%d0
        beq.s   setcount
        moveq   #1,%d7
        cmpi.b  #'O',%d0
        bne.s   keyloop
setcount:
        move.b  #0x31,0xe8e00d          | SRAM write enable
        move.b  %d7,0xed005a
        move.b  #0x00,0xe8e00d
        moveq   #0,%d1
        moveq   #21,%d2
        lea     s_set(%pc),%a1
        bsr     printat
        moveq   #0,%d0
        move.b  0xed005a,%d0
        bsr     printhex2
        lea     s_reset(%pc),%a1
        bsr     print
        bra.s   keyloop

printat:
        moveq   #0x23,%d0               | _B_LOCATE
        trap    #15
print:
        moveq   #0x21,%d0               | _B_PRINT
        trap    #15
        rts

printhex8:
        moveq   #7,%d3
        bra.s   printhex
printhex2:
        ror.l   #8,%d0
        moveq   #1,%d3
printhex:
        lea     hexbuf(%pc),%a1
4:      rol.l   #4,%d0
        move.b  %d0,%d1
        andi.b  #15,%d1
        addi.b  #'0',%d1
        cmpi.b  #'9',%d1
        bls.s   5f
        addq.b  #7,%d1
5:      move.b  %d1,(%a1)+
        dbra    %d3,4b
        clr.b   (%a1)
        lea     hexbuf(%pc),%a1
        bra.s   print

s_title: .asciz "MPX68K SASI MULTI-DRIVE TEST   SRAM $ED005A (SASI HD count) was $"
s_hd:    .asciz "HD$"
s_d0:    .asciz "  _B_READ d0=$"
s_data:  .asciz "  record 0: "
s_help:  .asciz "F: set SASI HD count to 15   O: set it back to 1   (takes effect after reset)"
s_set:   .asciz "SRAM $ED005A is now $"
s_reset: .asciz " - reset to apply"
        .even
hexbuf: .space  12
