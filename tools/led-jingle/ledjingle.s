| ledjingle.s -- X68000 self-booting Christmas demo for MPX68K.
|
| Plays the chorus of "Jingle Bells" (J. L. Pierpont, 1857, public domain)
| on the YM2151 (melody on channel 0, bass on channel 1) and moves a light
| across the seven keyboard LEDs in time with the melody:
|
|   - each melody note moves the light one LED along the keyboard, back
|     and forth in physical order (ひらがな 全角 かな ローマ字 INS コード入力 CAPS)
|   - half notes light every LED
|   - whole notes make every LED sparkle
|   - all LEDs go dark between notes, so the light blinks with the rhythm
|
| Any key stops the music; another key starts it again from the top.
| Open Window > Software Keyboard in MPX68K to see the LEDs.
|
| Runs from the floppy boot sector using only the hardware and IPLROM IOCS
| (_B_KEYINP $00, _B_KEYSNS $01, _CRTMOD $10, _B_PRINT $21, _B_LOCATE $23,
| _OS_CUROF $AF) -- no Human68k, no copyrighted content on the disk.
| Position independent; must fit in the 1024-byte boot sector.
|
| Assemble with GNU binutils for m68k (see build.sh). The note tables
| come from gen_song.py.

        .equ    OPM_ADR,  0xe90001
        .equ    OPM_DATA, 0xe90003      | data on write, status on read
        .equ    MFP_GPIP, 0xe88001      | bit 4: V-DISP
        .equ    MFP_TSR,  0xe8802d      | bit 7: transmit buffer empty
        .equ    MFP_UDR,  0xe8802f      | keyboard commands go out here
        .equ    TICK,     13            | frames per eighth note (~128 BPM at 55.5Hz)
        .equ    GATE,     2             | frames of silence before the next note

        .text
        .global entry
entry:
        bra.s   start
        .ascii  "MPX68K JINGLE"         | id string
        .even
start:
        moveq   #0x10,%d0               | _CRTMOD 16: 768x512, clears screen
        moveq   #16,%d1
        trap    #15
        move.l  #0xaf,%d0               | _OS_CUROF
        trap    #15
        moveq   #8,%d1
        moveq   #6,%d2
        moveq   #0x23,%d0               | _B_LOCATE
        trap    #15
        lea     s_msg(%pc),%a1
        moveq   #0x21,%d0               | _B_PRINT
        trap    #15

| ---- YM2151 set-up ----------------------------------------------------
        moveq   #7,%d3                  | key off channels 0-7
1:      moveq   #0x08,%d1
        move.b  %d3,%d2
        bsr     opmw
        dbra    %d3,1b
        moveq   #0x0f,%d1               | noise off
        moveq   #0,%d2
        bsr     opmw
        moveq   #1,%d4                  | load the voice into channels 1 and 0
2:      lea     voice(%pc),%a0
3:      moveq   #0,%d1
        move.b  (%a0)+,%d1
        beq.s   4f
        add.b   %d4,%d1                 | register + channel
        move.b  (%a0)+,%d2
        bsr     opmw
        bra.s   3b
4:      dbra    %d4,2b

        lea     vars(%pc),%a6           | (a6) = LED pattern wanted

| ---- play --------------------------------------------------------------
restart:
        lea     melody(%pc),%a2
        lea     bass(%pc),%a3
        moveq   #0,%d4                  | frames left in the melody note
        moveq   #0,%d5                  | frames left in the bass note
        moveq   #11,%d6                 | light position, 0-11 (ping-pong);
                                        | the first note moves it to 0
        moveq   #-1,%d7                 | LED pattern last sent (none yet)
        moveq   #0,%d3                  | 1 while the LEDs sparkle

frame:
        bsr     vwait

        tst.w   %d4                     | ---- melody (channel 0) ----
        bne.s   1f
        tst.b   (%a2)
        bne.s   0f
        lea     melody(%pc),%a2         | end of the chorus: from the top
        lea     bass(%pc),%a3
        moveq   #0,%d5
0:      moveq   #0,%d0
        bsr     note                    | d4 = length in frames
        move.w  %d1,%d4
        bsr     lights
1:      subq.w  #1,%d4
        cmpi.w  #GATE,%d4
        bne.s   2f
        moveq   #0,%d0
        bsr     keyoff
        clr.b   (%a6)                   | dark between notes
        moveq   #0,%d3

2:      tst.w   %d5                     | ---- bass (channel 1) ----
        bne.s   3f
        tst.b   (%a3)
        bne.s   0f
        lea     bass(%pc),%a3
0:      exg     %a2,%a3
        moveq   #1,%d0
        bsr     note
        exg     %a2,%a3
        move.w  %d1,%d5
3:      subq.w  #1,%d5
        cmpi.w  #GATE,%d5
        bne.s   4f
        moveq   #1,%d0
        bsr     keyoff

4:      tst.b   %d3                     | sparkle: flip every LED each 4 frames
        beq.s   5f
        move.w  %d4,%d0
        andi.w  #3,%d0
        bne.s   5f
        eori.b  #0x7f,(%a6)
5:      bsr     ledsend

        moveq   #0x01,%d0               | _B_KEYSNS
        trap    #15
        tst.l   %d0
        beq.s   frame
        moveq   #0x00,%d0               | _B_KEYINP: take the key
        trap    #15
        moveq   #0,%d0                  | stop: silence and dark LEDs
        bsr     keyoff
        moveq   #1,%d0
        bsr     keyoff
        clr.b   (%a6)
        bsr     ledsend
        moveq   #0x00,%d0               | wait for a key, then start over
        trap    #15
        bra     restart

| Start the next note of the track at a2 on channel d0.
| Returns d1.w = length in frames, d2.b = length in eighths; a2 advanced.
note:
        bsr.s   keyoff
        moveq   #0x28,%d1               | KC
        add.b   %d0,%d1
        move.b  (%a2)+,%d2
        bsr.s   opmw
        moveq   #0x30,%d1               | KF +5/64: back to pitch after the
        add.b   %d0,%d1                 | 2-semitone 4MHz correction
        moveq   #0x14,%d2
        bsr.s   opmw
        moveq   #0x08,%d1               | key on all four operators
        moveq   #0x78,%d2
        add.b   %d0,%d2
        bsr.s   opmw
        moveq   #0,%d2
        move.b  (%a2)+,%d2
        move.w  %d2,%d1
        mulu    #TICK,%d1
        rts

keyoff:                                 | d0 = channel
        moveq   #0x08,%d1
        move.b  %d0,%d2
                                        | fall through
opmw:                                   | YM2151 register d1 = d2
1:      tst.b   OPM_DATA
        bmi.s   1b
        move.b  %d1,OPM_ADR
2:      tst.b   OPM_DATA
        bmi.s   2b
        move.b  %d2,OPM_DATA
        rts

| Choose the LED pattern for a melody note of d2 eighths.
lights:
        moveq   #0x7f,%d0               | whole note: sparkle
        cmpi.b  #8,%d2
        bcs.s   1f
        moveq   #1,%d3
        bra.s   3f
1:      cmpi.b  #4,%d2                  | half note: everything on
        bcc.s   3f
        addq.b  #1,%d6                  | otherwise move the light one step
        cmpi.b  #12,%d6
        bcs.s   2f
        moveq   #0,%d6
2:      moveq   #0,%d1
        move.b  %d6,%d1
        lea     ledpos(%pc),%a0
        move.b  (%a0,%d1.w),%d1
        moveq   #0,%d0
        bset    %d1,%d0
3:      move.b  %d0,(%a6)
        rts

| Send the wanted pattern to the keyboard if it changed. The LED command
| is $80 | bits 0-6, where 0 lights the LED (かな ローマ字 コード入力 CAPS
| INS ひらがな 全角).
ledsend:
        move.b  (%a6),%d0
        cmp.b   %d7,%d0
        beq.s   2f
        move.b  %d0,%d7
        not.b   %d0                     | active low; bit 7 becomes 1
        move.w  #4000,%d1               | wait for the transmitter, but
1:      btst    #7,MFP_TSR              | never forever
        dbne    %d1,1b
        move.b  %d0,MFP_UDR
2:      rts

vwait:                                  | wait for the start of the next frame
1:      btst    #4,MFP_GPIP
        bne.s   1b
2:      btst    #4,MFP_GPIP
        beq.s   2b
        rts

| LED bit for each light position, left to right on the keyboard and back:
| ひらがな 全角 かな ローマ字 INS コード入力 CAPS コード入力 INS ローマ字 かな 全角
ledpos: .byte   5,6,0,1,4,2,3,2,4,1,0,6

| Bell-like electric piano (CON 4: M1->C1 + M2->C2), as register/value
| pairs for channel 0; 0 ends the list.
voice:  .byte   0x20,0xd4               | L+R, FB 2, CON 4
        .byte   0x38,0x00               | no LFO
        .byte   0x40,0x01, 0x48,0x0e, 0x50,0x01, 0x58,0x31   | DT1/MUL M1 M2 C1 C2
        .byte   0x60,0x22, 0x68,0x30, 0x70,0x08, 0x78,0x10   | TL
        .byte   0x80,0x1f, 0x88,0x1f, 0x90,0x1f, 0x98,0x1f   | KS/AR
        .byte   0xa0,0x08, 0xa8,0x12, 0xb0,0x06, 0xb8,0x05   | D1R
        .byte   0xc0,0x02, 0xc8,0x04, 0xd0,0x02, 0xd8,0x02   | D2R
        .byte   0xe0,0x37, 0xe8,0xf7, 0xf0,0x27, 0xf8,0x37   | D1L/RR
        .byte   0

melody:
        .byte   0x51,2, 0x51,2, 0x51,4, 0x51,2, 0x51,2, 0x51,4, 0x51,2, 0x55,2
        .byte   0x4c,3, 0x4e,1, 0x51,8, 0x52,2, 0x52,2, 0x52,3, 0x52,1, 0x52,2
        .byte   0x51,2, 0x51,2, 0x51,1, 0x51,1, 0x51,2, 0x4e,2, 0x4e,2, 0x51,2
        .byte   0x4e,4, 0x55,4, 0x51,2, 0x51,2, 0x51,4, 0x51,2, 0x51,2, 0x51,4
        .byte   0x51,2, 0x55,2, 0x4c,3, 0x4e,1, 0x51,8, 0x52,2, 0x52,2, 0x52,3
        .byte   0x52,1, 0x52,2, 0x51,2, 0x51,2, 0x51,1, 0x51,1, 0x55,2, 0x55,2
        .byte   0x52,2, 0x4e,2, 0x4c,8
        .byte   0
bass:
        .byte   0x2c,4, 0x25,4, 0x2c,4, 0x25,4, 0x2c,4, 0x25,4, 0x2c,4, 0x25,4
        .byte   0x22,4, 0x2c,4, 0x2c,4, 0x25,4, 0x2e,4, 0x28,4, 0x25,4, 0x2e,4
        .byte   0x2c,4, 0x25,4, 0x2c,4, 0x25,4, 0x2c,4, 0x25,4, 0x2c,4, 0x25,4
        .byte   0x22,4, 0x2c,4, 0x2c,4, 0x25,4, 0x25,4, 0x2a,4, 0x2c,8
        .byte   0
s_msg:  .ascii  "MERRY CHRISTMAS!  -  Jingle Bells on the X68000 keyboard LEDs\r\n\r\n"
        .ascii  "        Watch the LEDs on the keyboard\r\n"
        .ascii  "        (MPX68K: Window > Software Keyboard).\r\n\r\n"
        .asciz  "        Any key: stop / start"
        .even
vars:   .space  2
