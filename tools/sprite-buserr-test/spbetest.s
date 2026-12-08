| spbetest.s -- X68000 self-booting checker for the sprite controller's
| CRT-mode-dependent address decode, for MPX68K.
|
| On the real machine the sprite registers ($EB0000-$EB07FF) and PCG/BG
| ($EB8000-$EBFFFF) are not decoded when CRTC R20 bits 4-0 are %1??1?, and
| an access there is a bus error. IOCS only treats %10110 (768x512) as
| "no sprites", so _SP_INIT in the other such modes runs into the bus error
| (STUDIO KAMADA, X68000 bugs, ROM #19).
|
| For each CRT mode in the table: _CRTMOD, read the mode back and R20, then
| under a bus error guard (vector 2): _SP_INIT, read $EB0000 (sprite
| register), $EB8000 (PCG) and $EB0808 (BG control). Afterwards it switches
| to mode 16 and prints one row per mode with the expected outcome worked out
| from the R20 that was really set.
|
| Runs from the floppy boot sector using only IPLROM IOCS services
| (_CRTMOD $10, _B_PRINT $21, _B_LOCATE $23, _OS_CUROF $AF, _SP_INIT $C0)
| -- no Human68k, no copyrighted content on the disk.
| Position independent; must fit in the 1024-byte boot sector.
|
| Assemble with GNU binutils for m68k (see build.sh).

        .equ    RESULTS, 0x3000         | 16 bytes per mode, past the boot sector
        | record: +0 mode asked  +2 mode read back  +4 R20
        |         +6 _SP_INIT bus error  +7 $EB0000  +8 $EB8000  +9 $EB0808
        |         +10 _SP_INIT d0

        .text
        .global entry
entry:
        bra.s   start
        .ascii  "MPX68K SPBETEST"
        .even
start:
        lea     old_vec(%pc),%a0
        move.l  0x8.w,(%a0)             | save the bus error vector
        lea     buserr(%pc),%a0
        move.l  %a0,0x8.w

        movea.l #RESULTS,%a3
        lea     modes(%pc),%a4
testloop:
        moveq   #0,%d1
        move.b  (%a4)+,%d1
        bmi.s   tested
        move.w  %d1,(%a3)
        moveq   #0x10,%d0               | _CRTMOD d1
        trap    #15
        moveq   #0x10,%d0               | _CRTMOD -1: current mode
        moveq   #-1,%d1
        trap    #15
        move.w  %d0,2(%a3)
        move.w  0xe80028,4(%a3)         | R20

        lea     r_spinit(%pc),%a2
        bsr     guarded
        move.b  %d7,6(%a3)
        move.l  %d0,10(%a3)
        lea     r_sp(%pc),%a2
        bsr     guarded
        move.b  %d7,7(%a3)
        lea     r_pcg(%pc),%a2
        bsr     guarded
        move.b  %d7,8(%a3)
        lea     r_bg(%pc),%a2
        bsr     guarded
        move.b  %d7,9(%a3)
        lea     16(%a3),%a3
        bra.s   testloop

tested:
        move.w  #-1,(%a3)               | end of the records
        move.l  old_vec(%pc),0x8.w

        moveq   #0x10,%d0               | _CRTMOD 16 to show the results
        moveq   #16,%d1
        trap    #15
        move.l  #0xaf,%d0               | _OS_CUROF
        trap    #15
        moveq   #0,%d1
        moveq   #0,%d2
        lea     s_title(%pc),%a1
        bsr     printat
        moveq   #0,%d1
        moveq   #2,%d2
        lea     s_head(%pc),%a1
        bsr     printat

        movea.l #RESULTS,%a3
        moveq   #3,%d2                  | row
rowloop:
        cmpi.w  #-1,(%a3)
        beq     finished
        moveq   #0,%d1
        bsr     locate
        move.w  (%a3),%d0
        bsr     printhex2
        moveq   #5,%d1
        bsr     locate
        move.w  2(%a3),%d0
        bsr     printhex2
        moveq   #10,%d1
        bsr     locate
        move.w  4(%a3),%d0
        bsr     printhex4

        moveq   #17,%d1                 | _SP_INIT
        bsr     locate
        lea     s_be(%pc),%a1
        tst.b   6(%a3)
        bne.s   1f
        lea     s_d0(%pc),%a1
        bsr     print
        move.l  10(%a3),%d0
        bsr     printhex8
        bra.s   2f
1:      bsr     print
2:
        moveq   #32,%d1
        move.b  7(%a3),%d0
        bsr     okbe
        moveq   #41,%d1
        move.b  8(%a3),%d0
        bsr     okbe
        moveq   #50,%d1
        move.b  9(%a3),%d0
        bsr     okbe

| expected: undecoded = (R20 & $12) == $12
|           _SP_INIT faults when undecoded and R20 bits 4-0 != %10110,
|           and returns -1 (refused) when R20 bits 4-0 == %10110
|           $EB0000/$EB8000 fault when undecoded; $EB0808 never faults
        move.w  4(%a3),%d0
        andi.w  #0x12,%d0
        cmpi.w  #0x12,%d0
        seq     %d4
        andi.b  #1,%d4                  | d4 = undecoded
        move.w  4(%a3),%d0
        andi.w  #0x1f,%d0
        cmpi.w  #0x16,%d0
        sne     %d5
        and.b   %d4,%d5                 | d5 = _SP_INIT should fault
        moveq   #0,%d6
        cmp.b   6(%a3),%d5
        sne     %d0
        or.b    %d0,%d6
        cmp.b   7(%a3),%d4
        sne     %d0
        or.b    %d0,%d6
        cmp.b   8(%a3),%d4
        sne     %d0
        or.b    %d0,%d6
        tst.b   9(%a3)
        sne     %d0
        or.b    %d0,%d6
        tst.b   %d4                     | undecoded but _SP_INIT should not
        beq.s   6f                      | fault: IOCS refused, so d0 = -1
        tst.b   %d5
        bne.s   6f
        cmpi.l  #-1,10(%a3)
        sne     %d0
        or.b    %d0,%d6
6:

        moveq   #59,%d1
        bsr     locate
        lea     s_pass(%pc),%a1
        tst.b   %d6
        beq.s   3f
        lea     s_fail(%pc),%a1
3:      bsr     print

        lea     16(%a3),%a3
        addq.w  #1,%d2
        bra     rowloop

finished:
        moveq   #0,%d1
        addq.w  #1,%d2
        lea     s_note(%pc),%a1
        bsr     printat
halt:   bra.s   halt

| ---- bus error guard ---------------------------------------------------
| Calls (a2). d7 = 1 when it took a bus error, else 0. The handler drops
| whatever stack the fault left and returns from guarded.
guarded:
        moveq   #0,%d7
        lea     save_sp(%pc),%a0
        move.l  %sp,(%a0)
        jsr     (%a2)
        rts
buserr:
        movea.l save_sp(%pc),%sp
        move.w  #0x2000,%sr
        moveq   #1,%d7
        rts

r_spinit:
        move.l  #0xc0,%d0               | _SP_INIT
        trap    #15
        rts
r_sp:   move.b  0xeb0000,%d0
        rts
r_pcg:  move.w  0xeb8000,%d0
        rts
r_bg:   move.w  0xeb0808,%d0
        rts

| ---- helpers -----------------------------------------------------------
okbe:                                   | d1=x, d0.b = bus error flag
        lea     s_be(%pc),%a1
        tst.b   %d0
        bne.s   printat
        lea     s_ok(%pc),%a1
printat:                                | d1=x, d2=y, a1=string
        bsr.s   locate
print:                                  | a1=string
        moveq   #0x21,%d0               | _B_PRINT
        trap    #15
        rts
locate:                                 | d1=x, d2=y
        moveq   #0x23,%d0               | _B_LOCATE
        trap    #15
        rts

printhex8:                              | d0.l
        moveq   #7,%d3
        bra.s   printhex
printhex4:                              | d0.w
        swap    %d0
        moveq   #3,%d3
        bra.s   printhex
printhex2:                              | d0.b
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

modes:   .byte  4, 6, 16, 17, 18, 19, 0xff
s_title: .asciz "MPX68K SPRITE DECODE / BUS ERROR TEST"
s_head:  .asciz "MODE CUR  R20    _SP_INIT       $EB0000  $EB8000  $EB0808  RESULT"
s_be:    .asciz "BUSERR"
s_ok:    .asciz "ok"
s_d0:    .asciz "d0="
s_pass:  .asciz "PASS"
s_fail:  .asciz "FAIL"
s_note:  .ascii "Expected when R20=%1??1?: $EB0000/$EB8000 BUSERR, $EB0808 ok,\r\n"
         .asciz "_SP_INIT BUSERR unless R20=%10110 (IOCS refuses sprites there)."
        .even
old_vec: .long  0
save_sp: .long  0
hexbuf:  .space 10
