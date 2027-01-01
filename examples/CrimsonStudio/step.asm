EXTERN StudioStep:PROC
EXTERN originalStep:QWORD
EXTERN finishStep:QWORD
.code
; 引擎刚从虚函数返回，调用方已经为易失寄存器和参数预留了栈空间。
; The engine just returned from a virtual call and has a valid outgoing argument area.
StudioStepHook PROC
    mov rcx, rdi
    call StudioStep
    test al, al
    jnz controlled
    jmp QWORD PTR [originalStep]
controlled:
    jmp QWORD PTR [finishStep]
StudioStepHook ENDP
END
