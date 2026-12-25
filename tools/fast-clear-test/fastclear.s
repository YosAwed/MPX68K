| MPX68K graphics fast-clear diagnostic. GNU as, MC68000, one IPL sector.
| No OS. Boot in supervisor mode. No disk access after the IPL jumps here.
| The CG ROM is read on the target. Its font is not embedded in this image.
        .equ    GPIP,0xe88001
        .equ    T0,0xe00000
        .equ    T1,0xe20000
        .equ    T2,0xe40000
        .equ    T3,0xe60000
        .equ    P0,0xc00000
        .equ    P1,0xc80000
        .equ    GOLD,0xbfc6
        .equ    CYAN,0xd1ba
        .equ    PANEL,96*128+8
        .equ    FONT,0xf3a800
        .text
        .global entry
entry:
        bra.s   start
        .ascii  "MPX68K FC TEST"
start:
        move.w  #0x2700,%sr
        lea     0x1f000,%sp
        lea     0xe80000,%a6
        lea     0xe82000,%a5
        clr.w   0x600(%a5)
        clr.w   0x2a(%a6)
        lea     timing(%pc),%a0
        movea.l %a6,%a1
        moveq   #8,%d0
tim:
        move.w  (%a0)+,(%a1)+
        dbra    %d0,tim
        moveq   #10,%d0
scroll:
        clr.w   (%a1)+               | R09..19
        dbra    %d0,scroll
        move.w  #0x0310,0x28(%a6)    | clear physical GVRAM by CPU
        lea     P0,%a0
        lea     T0,%a1
        moveq   #0,%d1
        moveq   #-1,%d0
wipe:
        move.l  %d1,(%a0)+
        move.l  %d1,(%a0)+
        move.l  %d1,(%a1)+
        move.l  %d1,(%a1)+
        dbra    %d0,wipe

        lea     T0,%a0
        moveq   #-1,%d1
        move.w  #8191,%d0
navy:
        move.l  %d1,(%a0)+
        dbra    %d0,navy
        lea     T0+PANEL,%a0
        moveq   #0,%d1
        bsr     block                | text aperture over graphics
        lea     T2+8*128,%a0
        moveq   #-1,%d1
        move.w  #767,%d0
band:
        move.l  %d1,(%a0)+
        dbra    %d0,band

        move.w  #CYAN,2(%a5)
        clr.w   0x200(%a5)
        move.w  #0x208e,0x202(%a5)
        move.w  #0xefbe,0x206(%a5)
        move.w  #GOLD,0x208(%a5)
        move.w  #0x3916,0x20a(%a5)
        move.w  #CYAN,0x20e(%a5)
        move.w  #0x6bc2,0x218(%a5)
        lea     title(%pc),%a1
        lea     T1+12*128+2,%a0
        bsr     put
        lea     msg(%pc),%a1
        lea     T1+174*128+4,%a0
        bsr     put
        lea     hint(%pc),%a1
        lea     T1+195*128+4,%a0
        bsr     put
        lea     label(%pc),%a1
        lea     T1+224*128+2,%a0
        bsr     put

restart:
        lea     phases(%pc),%a4
        moveq   #2,%d7
phase:
        move.w  #0x20,0x600(%a5)
        move.w  (%a4)+,0x28(%a6)
        move.w  (%a4)+,0x400(%a5)
        move.w  (%a4)+,0x500(%a5)
        move.w  (%a4)+,%d4           | display enable
        move.w  (%a4)+,0x2a(%a6)     | selected 4-bit planes
        move.w  (%a4)+,(%a5)         | palette 0, fixed for the entire phase
        movea.l (%a4)+,%a2           | front page
        movea.l (%a4)+,%a3           | hidden page
        move.l  %a2,-(%sp)
        movea.l %a4,%a1
        lea     T1+42*128+2,%a0
        bsr     put
        lea     T1+64*128+2,%a0
        bsr     put
        movea.l %a1,%a4
        movea.l (%sp)+,%a2

        | Case A shows palette 0 through a text window. B and C put
        | a two-colour text grid behind the visible graphics page.
        lea     T2+PANEL,%a0
        moveq   #0,%d1
        moveq   #15,%d5
        cmpi.w  #2,%d7
        beq.s   base
        moveq   #-1,%d1
        move.w  #255,%d5
base:
        bsr     block
        lea     T3+PANEL,%a0
        andi.l  #0xff00ff00,%d1
        moveq   #63,%d2
grid:
        bsr     row
        move.w  %d2,%d0
        andi.w  #7,%d0
        bne.s   next
        ror.l   #8,%d1
next:
        dbra    %d2,grid

        movea.l %a2,%a0
        adda.l  #96*1024+64*2,%a0
        move.l  #0x00010001,%d3
        moveq   #63,%d2
line:
        moveq   #63,%d1
dot:
        move.l  %d3,(%a0)+
        dbra    %d1,dot
        lea     768(%a0),%a0
        dbra    %d2,line
        lea     T1+230*128+10,%a0
        moveq   #5,%d1
resetbars:
        clr.b   (%a0)
        clr.b   128(%a0)
        clr.b   256(%a0)
        addq.l  #3,%a0
        dbra    %d1,resetbars
        move.w  %d4,0x600(%a5)
        lea     T1+230*128+10,%a0
        adda.l  #0x3fdfe,%a3
        adda.l  #0x20100,%a2
        moveq   #5,%d6
pulse:
        | Leave the image static. Never rewrite the front page or palettes.
        bsr     pause
        move.w  #0x00ff,(%a3) | (255,255), stride 512
        move.w  (%a3),%d0
        and.w   %d5,%d0
        cmp.w   %d5,%d0
        bne.s   bad
        move.w  #2,0x480(%a6)
        moveq   #1,%d1
        bsr     waitfc               | see busy rise before waiting for fall
        moveq   #0,%d1
        bsr     waitfc

        move.w  (%a3),%d0
        and.w   %d5,%d0
        bne.s   bad
        move.w  (%a2),%d0     | (128,128) must still hold code 1
        and.w   %d5,%d0
        cmpi.w  #1,%d0
        bne.s   bad
        st      (%a0)
        st      128(%a0)
        st      256(%a0)
        addq.l  #3,%a0
        dbra    %d6,pulse
        bsr     pause
        dbra    %d7,phase
        bra     restart

bad:
        lea     memory_error(%pc),%a1
        bra.s   stop
timeout:
        lea     busy_error(%pc),%a1
stop:
        move.w  #0x37d2,0x206(%a5)
        lea     T1+224*128+2,%a0
        bsr     put
stopped:
        bra.s   stopped

waitfc:
        move.l  #0x80000,%d2
poll:
        move.w  0x480(%a6),%d0
        lsr.w   #1,%d0
        eor.w   %d1,%d0
        btst    #0,%d0
        beq.s   done
        subq.l  #1,%d2
        bne.s   poll
        bra.s   timeout
done:
        rts

pause:
        moveq   #31,%d1
active:
        btst    #4,GPIP
        beq.s   active
blank:
        btst    #4,GPIP
        bne.s   blank
        dbra    %d1,active
        rts

block:
        moveq   #63,%d2
blockrow:
        bsr.s   row
        dbra    %d2,blockrow
        rts
row:
        move.l  %d1,(%a0)+
        move.l  %d1,(%a0)+
        move.l  %d1,(%a0)+
        move.l  %d1,(%a0)+
        lea     112(%a0),%a0
        rts
put:
        moveq   #0,%d0
        move.b  (%a1)+,%d0
        beq.s   done
        lsl.w   #4,%d0
        lea     FONT,%a2
        adda.w  %d0,%a2
        moveq   #15,%d1
glyph:
        move.b  (%a2)+,(%a0)
        lea     128(%a0),%a0
        dbra    %d1,glyph
        lea     -2047(%a0),%a0
        bra.s   put

timing:
        .word   0x2d,4,6,0x26,0x237,5,0x28,0x228,0x1b
phases:
        .word   0x0010,0,0x12e4,0x21,0x02,GOLD
        .long   P0,P1
        .asciz  "A    16 COL   SHOW 0  CLR 1"
        .asciz  "GOLD FLASH       R21  $0002"
        .word   0x0110,1,0x09e4,0x23,0x0c,0
        .long   P0,P1
        .asciz  "B   256 COL   SHOW 0  CLR 1"
        .asciz  "GRID FLASH       R21  $000C"
        .word   0x0110,1,0x09e4,0x2c,0x03,0
        .long   P1,P0
        .asciz  "C   256 COL   SHOW 1  CLR 0"
        .asciz  "GRID FLASH       R21  $0003"
title:  .asciz  "MPX68K  /  FAST CLEAR   31K"
msg:    .asciz  "CYAN  >  FLASH  >  CYAN"
hint:   .asciz  "NO FLASH / STUCK = FAIL"
label:  .asciz  "VRAM"
memory_error: .asciz "VRAM ERROR"
busy_error:   .asciz "FC TIMEOUT"
        .even
