%ifdef CONFIG
{
  "Env": { "FEX_X87REDUCEDPRECISION" : "1" },
  "RegData": {
    "RAX": "0xfffffffffffffc10",
    "RBX": "0xfffffffffffffc10",
    "RCX": "0",
    "RSI": "0x8000000000000000",
    "RDI": "0x80000000",
    "RDX": "0x8000"
  }
}
%endif

; With reduced precision, storing a value as a 64-bit integer converted the whole 128-bit register. What was left in the
; upper half by an earlier vector operation (AFP.NEP has scalar operations keep it) could then raise the invalid flag, and
; the integer indefinite value was stored in place of a good one.
; Also checks that the truncating stores write the integer indefinite value when the number doesn't fit.

fninit
movaps xmm0, [rel .junk]

paddd xmm0, [rel .junk]
paddd xmm1, [rel .junk]
paddd xmm2, [rel .junk]
fild dword [rel .int32]
fild word [rel .int16]
faddp
fistp qword [rel .res_round]

paddd xmm0, [rel .junk]
paddd xmm1, [rel .junk]
paddd xmm2, [rel .junk]
fild dword [rel .int32]
fild word [rel .int16]
faddp
fisttp qword [rel .res_trunc]

; Neither store was invalid.
fnstsw ax
movzx ecx, ax
and ecx, 1

fld qword [rel .large]
fisttp qword [rel .res_large_64]
fld qword [rel .large]
fisttp dword [rel .res_large_32]
fld qword [rel .large]
fisttp word [rel .res_large_16]

mov rax, qword [rel .res_round]
mov rbx, qword [rel .res_trunc]
mov rsi, qword [rel .res_large_64]
mov edi, dword [rel .res_large_32]
movzx edx, word [rel .res_large_16]

hlt

align 4096
.junk:
dq 0x7ff8000000000001, 0x7ff8000000000001
.large:
dq 1.0e30
.int32:
dd -998
.int16:
dw -10

align 4096
.res_round:
dq 0
.res_trunc:
dq 0
.res_large_64:
dq 0
.res_large_32:
dq 0
.res_large_16:
dq 0
