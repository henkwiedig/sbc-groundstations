@ gated capture (2 of 3 NTSC lines) + 8+8 pack + SDIO streaming. param 0x171c00: number of captures, 1=capture on
 .syntax unified
 .cpu cortex-m4
 .thumb
 .equ MAGIC,0x171ff0
 .equ RES,0x171800
 .equ PAR,0x171c00
 .equ DESC,0x171d00
 .equ SLOT,0x5c00           @ 23552 bytes = 46 blocks: header + 4 x 5760
 .equ NSLOT,8
 .equ SAVE,0x172000
 .equ oHDR,60
 .equ N,2880
 .equ oUS,0
 .equ oCAP,4
 .equ oFILL,8
 .equ oDONE,12
 .equ oDROP,16
 .equ oLATE,20
 .equ oTURN,24
 .equ oMAXQ,28
 .equ oBAD,32
 .equ oT0,36
 .equ oWIDX,40
 .equ oPART,44
 .equ oSIDX,48
 .equ oISS,52
 .equ oPACK,56
 .equ oS0,64
 .equ oKK,72
 .equ oFULL,76
 .equ oWHY,80
 .equ SCHED,525         @ captures per schedule period
 .equ PERIOD,100291    @ its length in us
 .equ oS1,68
 .global _start
 .thumb_func
_start:
 ldr r12,[r1]
 push {r0-r3}
 ldr r0,=MAGIC
 cmp r12,r0
 pop {r0-r3}
 beq go
 ldr pc,=0x00152519
 .ltorg
 .thumb_func
go:
 push {r0-r12,lr}
 mrs r0,PRIMASK
 push {r0,r1}
 cpsid i
 ldr r10,=RES
 mov r0,#0
 mov r1,#0
1: str r0,[r10,r1]
 add r1,r1,#4
 cmp r1,#96
 bne 1b
 ldr r0,=SAVE               @ save allocator headers (xx01aaxx) inside the slots
 mov r5,#0
 ldr r6,=slots
20: ldr r1,[r6],#4
 mov r2,#(SLOT/4)
21: ldr r3,[r1]
 ubfx r4,r3,#8,#16
 cmp r4,#0x1aa
 bne 22f
 cmp r5,#1024
 bhs 22f
 stmia r0!,{r1,r3}
 add r5,r5,#1
22: add r1,r1,#4
 subs r2,r2,#1
 bne 21b
 ldr r1,=slots_end
 cmp r6,r1
 bne 20b
 str r5,[r10,#oHDR]
 ldr r11,=0x40320120
 ldr r9,=0x40240000
 ldr r7,=0x40342000
 ldr r1,[r7]
 ldr r2,[r7,#0x2c]
 str r1,[r10,#oS0]
 str r2,[r10,#oS1]
 bic r2,r2,#0x8f
 orr r2,r2,#2
 str r2,[r7,#0x2c]
 ldr r1,=0x00f00010
 str r1,[r7]
 ldr r0,[r11]
 add r0,r0,#20
 str r0,[r10,#oT0]
cycle:
 @ planned start = T0 + (kk*572 + kk/175*191)/3, T0 moves on every 525 captures
 ldr r0,[r10,#oKK]
 mov r1,#572
 mov r3,#175
 udiv r2,r0,r3              @ frames so far: shift by one line each
 mul r0,r0,r1
 mov r3,#191
 mla r0,r2,r3,r0
 mov r1,#3
 udiv r0,r0,r1
 ldr r1,[r10,#oT0]
 add r4,r0,r1               @ r4 = planned start
 ldr r0,[r11]
 subs r0,r0,r4
 ble 2f
 ldr r1,[r10,#oLATE]        @ already past the start time
 add r1,r1,#1
 str r1,[r10,#oLATE]
2: ldr r0,[r11]
 subs r0,r0,r4
 blt 2b
 ldr r0,=0x361
 str r0,[r7,#4]
 add r5,r4,#128             @ stop time
3: bl service
 ldr r0,[r11]
 subs r0,r0,r5
 blt 3b
 ldr r6,[r11]
 ldr r0,=0x369
 str r0,[r7,#4]
 mov r3,#0x4000
4: ldr r2,[r7,#0x228]
 cmp r2,#0
 bge 5f
 subs r3,r3,#1
 bne 4b
5: mov r0,#0
 str r0,[r7,#4]
 @ slot free?
 ldr r0,[r10,#oPART]
 cbnz r0,6f
 ldr r1,[r10,#oFILL]
 ldr r2,[r10,#oDONE]
 sub r1,r1,r2
 ldr r2,[r10,#oMAXQ]
 cmp r1,r2
 it hi
 strhi r1,[r10,#oMAXQ]
 cmp r1,#NSLOT
 blo 6f
 ldr r1,[r10,#oDROP]
 add r1,r1,#1
 str r1,[r10,#oDROP]
 ldr r1,[r10,#oFULL]        @ host stopped reading for 1000 captures (190 ms): quit
 add r1,r1,#1
 str r1,[r10,#oFULL]
 cmp r1,#1000
 blo 8f
 mov r1,#1
 str r1,[r10,#oWHY]
 b fin
6: @ destination
 mov r1,#0
 str r1,[r10,#oFULL]
 ldr r1,=slots
 ldr r2,[r10,#oWIDX]
 ldr r1,[r1,r2,lsl #2]
 cbnz r0,7f
 ldr r2,=0x1f5bfc           @ header: len 0x5bfc, type 0x1f
 str r2,[r1]
7: add r1,r1,#4
 mov r3,#(N*2)
 mla r1,r0,r3,r1
 bl pack
 ldr r0,[r10,#oPART]
 add r0,r0,#1
 cmp r0,#4
 bne 9f
 ldr r1,=slots
 ldr r2,[r10,#oWIDX]
 ldr r2,[r1,r2,lsl #2]
 add r2,r2,#0x5a00          @ trailer at slot + 23044
 ldr r1,[r10,#oFILL]
 str r1,[r2,#4]
 ldr r3,[r10,#oT0]
 sub r3,r4,r3
 str r3,[r2,#8]             @ planned start of the 4th capture, us since T0
 ldr r3,[r10,#oCAP]
 str r3,[r2,#12]
 ldr r1,[r10,#oFILL]
 add r1,r1,#1
 str r1,[r10,#oFILL]
 ldr r1,[r10,#oWIDX]
 add r1,r1,#1
 cmp r1,#NSLOT
 it eq
 moveq r1,#0
 str r1,[r10,#oWIDX]
 mov r0,#0
9: str r0,[r10,#oPART]
8: @ sample flags at both ends of the capture
 ldr r1,=0x100000
 ldr r2,=0x000f000f
 ldr r0,[r1,#40]
 and r0,r0,r2
 cmp r0,#3
 bne 10f
 add r1,r1,#0x2c00
 ldr r0,[r1,#0xc0]          @ word 2864
 and r0,r0,r2
 cmp r0,#3
 beq 11f
10: ldr r0,[r10,#oBAD]
 add r0,r0,#1
 str r0,[r10,#oBAD]
11: ldr r0,[r11]
 sub r0,r0,r6
 ldr r1,[r10,#oTURN]
 cmp r0,r1
 it hi
 strhi r0,[r10,#oTURN]
 ldr r1,[r10,#oPACK]
 add r1,r1,r0
 str r1,[r10,#oPACK]        @ sum of turnaround
 ldr r0,[r10,#oKK]
 add r0,r0,#1
 movw r1,#SCHED
 cmp r0,r1
 bne 14f
 ldr r1,=PERIOD
 ldr r2,[r10,#oT0]
 add r2,r2,r1
 str r2,[r10,#oT0]
 mov r0,#0
14: str r0,[r10,#oKK]
 ldr r0,[r10,#oCAP]
 add r0,r0,#1
 str r0,[r10,#oCAP]
 ldr r1,=PAR
 ldr r1,[r1]
 cmp r0,r1
 blo cycle
fin:
 ldr r0,[r11]
 ldr r1,[r10,#oT0]
 sub r0,r0,r1
 str r0,[r10,#oUS]
 @ drain
 ldr r5,[r11]
12: bl service
 ldr r0,[r10,#oFILL]
 ldr r1,[r10,#oDONE]
 cmp r0,r1
 beq 13f
 ldr r0,[r11]
 sub r0,r0,r5
 cmp r0,#0x200000
 blo 12b
13: ldr r0,=SAVE
 ldr r5,[r10,#oHDR]
 cbz r5,24f
23: ldmia r0!,{r1,r3}
 str r3,[r1]
 subs r5,r5,#1
 bne 23b
24: ldr r1,[r10,#oS0]
 str r1,[r7]
 ldr r1,[r10,#oS1]
 str r1,[r7,#0x2c]
 pop {r0,r1}
 msr PRIMASK,r0
 pop {r0-r12,lr}
 ldr pc,=0x00152519
 .ltorg
 .thumb_func
service:                     @ uses r0-r3; one transfer in the hardware queue at a time
 ldr r0,[r10,#oISS]
 ldr r1,[r10,#oDONE]
 cmp r0,r1
 beq 1f
 ldr r2,[r9,#0x1c]
 tst r2,#0x800
 beq 9f
 ldr r2,[r9,#0x194]
 mov r2,#0x800
 str r2,[r9,#0x18]
 add r1,r1,#1
 str r1,[r10,#oDONE]
1: ldr r2,[r10,#oFILL]
 cmp r2,r0
 beq 9f
 add r0,r0,#1
 str r0,[r10,#oISS]
 ldr r0,[r10,#oSIDX]
 add r1,r0,#1
 cmp r1,#NSLOT
 it eq
 moveq r1,#0
 str r1,[r10,#oSIDX]
 ldr r1,=slots
 ldr r1,[r1,r0,lsl #2]
 ldr r0,=DESC
 str r1,[r0]
 mov r1,#0
 str r1,[r0,#4]
 ldr r1,=(0x80000000+SLOT)
 str r1,[r0,#8]
 dsb
 mov r1,#0x40
 str r1,[r9,#0x148]
2: ldr r1,[r9,#0x148]
 tst r1,#0x80
 bne 2b
 str r0,[r9,#0x168]
 ldr r1,[r9,#0x16c]
 add r1,r1,#1
 str r1,[r9,#0x16c]
 mov r1,#0x40
 str r1,[r9,#0x14c]
9: bx lr
 .ltorg
 .thumb_func
pack:                        @ r1 = destination
 push {r4-r12,lr}
 ldr r0,=0x100000
 mov r2,#(N/8)
1: ldmia r0!,{r3-r10}
 uxtb16 r3,r3,ror #8
 uxtb16 r4,r4,ror #8
 uxtb16 r5,r5,ror #8
 uxtb16 r6,r6,ror #8
 uxtb16 r7,r7,ror #8
 uxtb16 r8,r8,ror #8
 uxtb16 r9,r9,ror #8
 uxtb16 r10,r10,ror #8
 orr r3,r3,r4,lsl #8
 orr r4,r5,r6,lsl #8
 orr r5,r7,r8,lsl #8
 orr r6,r9,r10,lsl #8
 stmia r1!,{r3-r6}
 subs r2,r2,#1
 bne 1b
 pop {r4-r12,pc}
 .ltorg
 .align 2
slots: .word 0x1a8000,0x1adc00,0x1b3800,0x1b9400,0x1c4000,0x1c9c00,0x1cf800,0x1d5400
slots_end:
